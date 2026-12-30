#!/usr/bin/env python3
"""Forza Motorsport 1 (original Xbox) tracks as new FM4
environments in a content pack. numpy, Pillow (Tools\\py).

    python fm1env.py build <env> [--source ISO|DIR] [--out data\\mods\\fm1tracks] [--stage DIR]
                       [--proof]                    --proof: only the proof objects (one road piece, one
                                                    building, one alpha-tested bush), the rest of the pack whole
                       [--sharp-dir DIR]            the sign pictures (default SHARP_DIR, from FM4_SCRATCH)
                       [--art-patches]              FM4ever Setup: the art and the sign pictures made here from
                                                    <art>\\patches over the player's own FM1 files (ensure_art)
                       [--no-logo-boards]           FM1's own four boards in place of the ones with FM4 / Xbox 360 logos
                                                    (LOGO_BOARDS): what a build makes when none of their FM4 sources match
                       [--progress] [--stop-file F] @progress lines; stop when the file appears (exit 2)
    python fm1env.py stage-art <env> [--source ISO|DIR] [--sharp-dir DIR]
                                                    (dev tree) the patches setup ships, into <art>\\patches
    python fm1env.py manifest <env> [--source ISO|DIR]
                                                    (dev tree) the disc files and art in convert_manifest.json
    python fm1env.py check <env> [--out ...]        offline: parse every render object, the .pvs, the .col and
                                                    the AI files back with the project's readers
    python fm1env.py install <env> <content root> [--allow-player-profile]
    python fm1env.py uninstall <env> <content root> [--allow-player-profile]

FM1 has no FM4-era counterpart to convert from (no FM3 objects, effects or visibility): every file is made
here from FM1's own data, on FM4 templates. Where each piece comes from (BORROWED = an FM4 stand-in, listed in
the build report):

  render objects   one FM4 version-6 object per FM1 (diffuse, lightmap, kind) group, built on a one-part,
                   one-sub-mesh FM4 template object of the donor environment (`TEMPLATES`): the template's header,
                   part and sub-mesh records and its compiled tail (materials, shader binding, the draw blocks of
                   its 7 passes), patched where they depend on the geometry (rmb_convert.patch_tail: vertex fetch
                   sizes, DRAW_INDX counts, the uv box copies), the vertices in the template's vertex format
                   (position, DEC3N normal, uv0, lightmap uv, tangent frame), FM1's strips as they are. FM1's mesh
                   frame (x, y up, z = +AI y) is mirrored to FM4's render frame (z = -AI y); FM1's triangle order
                   then faces the way FM4's does
  textures         FM1's DXT1 / DXT5 chains as BIX1 pairs (Xenos tiling, FM4's gamma format word), FM1's sizes; a
                   DXT5 texture whose alpha no material reads becomes DXT1 losslessly (the colour blocks re-coded
                   into BC1's four-colour mode)
  effects, sky     the donor's compiled effects, its sky dome, sun and resident texture container (.stx.bin):
                   BORROWED; FM1's animated signs on Motegi's filmstrip object and effect (`ANIM_SIGNS`); FM1's lit
                   signs neutral and brighter on a lightmap of their own (`SIGN_GLOW`)
  visibility      a new .pvs (FPVS 27): FM1's objects as world-space instances, sections every 50 m of the AI
                   line listing what is within reach (by size), every listed object's textures streamed
  collision        FM1's .col (the same grid layout, little-endian, 16-byte vertices, 28-byte triangles) in FM4's
                   form (big-endian, 32 / 32 bytes); surface kinds as FM1 numbers them (`SURFACE_KINDS`)
  AI               FM1's line, segments, driver levels, interaction lines (the same MLP schemas) big-endian
  cameras          FM1's TrackSegCams (fm3track.convert_cams); pre-race: a vista of FM1's, then the donor's car
                   cuts on this line (fm3env.prerace's rule)
  environment      TrackSettings (the donor's Sunset file with the dusk values of `settings_override`), the donor's
                   Sunset car cube, the donor's median light probe along the line: BORROWED
  database         Environments, EnvironmentTimeOfDay, ContentOffers / Mapping, Tracks, StartGridPositions (FM1's
                   start points), SplitPoints, TurnSections, TrackStartingMerges, TrackPittingZones (FM1's
                   quickpreview.xml and segments)
  strings          the shared strings pack (fm3track.ENV_PORTS)
  UI art           placeholders (listed)
"""
import argparse
import collections
import copy
import hashlib
import io
import json
import math
import os
import re
import shutil
import struct
import sys
import zlib
from collections import Counter, OrderedDict
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "data"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm1anim                                     # noqa: E402
import fm1track as f1                              # noqa: E402
import fm3track                                    # noqa: E402
import rmb_convert as rc                           # noqa: E402
import track_mesh as tm                            # noqa: E402
from fm3track import ci, log, rows                 # noqa: E402
from fm4track import read_mlp                      # noqa: E402
from fzip import FZip, write_zip, check_layout, TRACK_ZIP_METHOD     # noqa: E402

OUT = fm3track.DATA / "mods" / "fm1tracks"
# the build cache (build --cache DIR; --no-cache: none): results of slow pure steps kept between runs, keyed on content
# hashes of their inputs and of the code that makes them, so a build after a small change redoes only what changed
# and writes the same bytes as a full one. Two things take most of a full build (a profiled Tokyo build: 634 s):
# working out each FM1 texture's format and size (fm1track.texture_chain decodes it, 432 s for 6,003 calls on 1,072
# textures) and the donor's slot colours (33 s).
CACHE_DIR = None
_TC_MEM = {}


_CODE_HASH = {}


def _code_hash(*paths):
    """A short hash of these source files' contents (part of every cache key that their code produces)."""
    k = tuple(str(p) for p in paths)
    if k not in _CODE_HASH:
        h = hashlib.sha1()
        for p in paths:
            h.update(Path(p).read_bytes())
        _CODE_HASH[k] = h.hexdigest()[:16]
    return _CODE_HASH[k]


def texture_chain(data):
    """fm1track.texture_chain, its (format, w, h) remembered per texture content (in memory and in CACHE_DIR); the
    levels are slices of `data` as there."""
    key = hashlib.sha1(data).hexdigest()
    head = _TC_MEM.get(key)
    if head is None and CACHE_DIR is not None:
        p = CACHE_DIR / "texchain" / f"{_code_hash(f1.__file__)}_{key}.json"
        if p.is_file():
            head = tuple(json.loads(p.read_text()))
    if head is None:
        r = f1.texture_chain(data)
        head = ("none",) if r is None else (r[0], r[1], r[2])
        if CACHE_DIR is not None:
            p = CACHE_DIR / "texchain" / f"{_code_hash(f1.__file__)}_{key}.json"
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(json.dumps(list(head)))
    _TC_MEM[key] = head
    if head[0] == "none":
        return None
    fmt, w, h = head
    if fmt == "X8R8G8B8":
        # an uncompressed texture (fm1track.x8r8g8b8_chain): its base level as DXT1 levels, as every other texture here
        enc = _TC_MEM.get(("dxt1", key))
        if enc is None:
            lv = f1.x8r8g8b8_chain(data)[2]
            rgba = np.frombuffer(f1.decode_x8r8g8b8(lv[0], w, h), np.uint8).reshape(h, w, 4)
            enc = _TC_MEM[("dxt1", key)] = _encode_image(rgba, False)
        return "DXT1", w, h, list(enc)
    out, pp = [], 0
    for _lw, _lh, n in f1._chain(w, h, 8 if fmt == "DXT1" else 16):
        out.append(data[pp:pp + n])
        pp += n
    return fmt, w, h, out


_SRC_KEY = None             # sha1 of the FM1 track's QuickPreview1.xb2 (build_scene), part of the memo keys
# module values that are caches or build settings, not inputs (left out of _deps_key)
_NOT_INPUTS = {"_TC_MEM", "_CODE_HASH", "CACHE_DIR", "_SRC_KEY", "_NOT_INPUTS", "_DEPS_MEM", "_PROGRESS", "SHARP_DIR",
               # (the tracks' configs: the cached steps take what they use of a track's cfg as arguments; ENVS reached a
               # step's code key only through a name that also names the `check` command, so every look-only change of a
               # cfg recomputed every cached step)
               "ENVS", "_BAKE", "_BAKE_WORKER", "_JOBS"}
_DEPS_MEM = {}               # _deps_key per function list, for one build (build() clears it)


def _value_key(v):
    if isinstance(v, (set, frozenset)):
        return "{" + ",".join(sorted(_value_key(x) for x in v)) + "}"
    if isinstance(v, dict):
        return "{" + ",".join(sorted(f"{_value_key(k)}:{_value_key(x)}" for k, x in v.items())) + "}"
    if isinstance(v, (list, tuple)):
        return "(" + ",".join(_value_key(x) for x in v) + ")"
    if isinstance(v, np.ndarray):
        return hashlib.sha1(np.ascontiguousarray(v).tobytes()).hexdigest()
    return repr(v)


def _deps_key(fns):
    """A hash of the code that `fns` run: their source, the module-level functions and classes of this module they use
    (recursively), the module-level values they read (constants, the runtime sets _ANIM_DUP / _FAR_STANDS) and the
    source files of the other modules they use."""
    import inspect
    import types
    mk = tuple(id(f) for f in fns)
    if mk in _DEPS_MEM:
        return _DEPS_MEM[mk]
    h = hashlib.sha1()
    seen = set()
    todo = list(fns)
    while todo:
        fn = todo.pop()
        fn = getattr(fn, "__wrapped__", fn)     # (a step-timing wrapper: the function itself)
        if id(fn) in seen:
            continue
        seen.add(id(fn))
        h.update(inspect.getsource(fn).encode())
        codes, names = [fn.__code__], set()
        while codes:
            c = codes.pop()
            names.update(c.co_names)
            codes.extend(k for k in c.co_consts if isinstance(k, types.CodeType))
        g = fn.__globals__
        for n in sorted(names):
            if n not in g or n in _NOT_INPUTS:
                continue
            v = getattr(g[n], "__wrapped__", g[n])
            if isinstance(v, types.FunctionType) and v.__module__ == fn.__module__:
                todo.append(v)
            elif isinstance(v, type) and v.__module__ == fn.__module__:
                h.update(f"{n}=".encode() + inspect.getsource(v).encode())
                todo.extend(m for m in vars(v).values() if isinstance(m, types.FunctionType))
            elif isinstance(v, types.ModuleType):
                f = getattr(v, "__file__", None)
                h.update(f"{n}={_code_hash(f) if f else v.__name__}".encode())
            elif isinstance(v, (types.FunctionType, types.BuiltinFunctionType, type)):
                f = getattr(inspect.getmodule(v), "__file__", None)
                h.update(f"{n}={_code_hash(f) if f else repr(v)}".encode())
            else:
                h.update(f"{n}={_value_key(v)}".encode())
    _DEPS_MEM[mk] = h.hexdigest()[:16]
    return _DEPS_MEM[mk]


def _memo(name, fns, compute, data_key=None):
    """compute() remembered in CACHE_DIR (pickled) under `data_key` (default: the FM1 source's hash) and the code key
    of `fns`."""
    data_key = _SRC_KEY if data_key is None else data_key
    if CACHE_DIR is None or data_key is None:
        return compute()
    return _memo_file(CACHE_DIR / "memo" / f"{name}_{data_key}_{_deps_key(fns)}.pkl", compute)


_MEMO_MAGIC = b"FM4MEMO1"
_MEMO_DAMAGED = []          # the entries found damaged (and made again) in this process


def _memo_file(p, compute):
    """compute() remembered in the file p: the pickle, its SHA-1 and _MEMO_MAGIC, written beside it and renamed into
    place (a build stopped half way leaves no half-written entry). An entry that does not check out - cut short, its
    bytes changed - is made again; one from before the check (no magic at its end) is taken when it unpickles."""
    import pickle
    if p.is_file():
        try:
            raw = p.read_bytes()
            if raw[-8:] == _MEMO_MAGIC:
                body = raw[:-28]
                if hashlib.sha1(body).digest() != raw[-28:-8]:
                    raise ValueError("checksum")
            else:
                body = raw
            return pickle.loads(body)
        except Exception:               # (damaged: made again below)
            _MEMO_DAMAGED.append(str(p))
    r = compute()
    p.parent.mkdir(parents=True, exist_ok=True)
    body = pickle.dumps(r, protocol=pickle.HIGHEST_PROTOCOL)
    tmp = p.with_name(f"{p.name}.{os.getpid()}.tmp")
    tmp.write_bytes(body + hashlib.sha1(body).digest() + _MEMO_MAGIC)
    os.replace(tmp, p)
    return r


def _encode_image(image, keep_alpha):
    """A picture's DXT1 mip levels (1-bit alpha when `keep_alpha`) as TextureSet.get makes them."""
    hf = _hf()
    h, w = image.shape[:2]
    chain = hf.mip_chain(image.astype(np.float64), max(w, h).bit_length())
    return [encode_dxt1a(lv) if keep_alpha else hf.encode_level(18, lv) for lv in chain]


def _bytes_key(*parts):
    h = hashlib.sha1()
    for p in parts:
        if isinstance(p, np.ndarray):
            h.update(f"{p.dtype}{p.shape}".encode())
            h.update(np.ascontiguousarray(p).tobytes())
        elif isinstance(p, (bytes, bytearray, memoryview)):
            h.update(bytes(p))
        elif isinstance(p, (list, tuple)):
            h.update(_bytes_key(*p).encode())
        else:
            h.update(repr(p).encode())
        h.update(b"|")
    return h.hexdigest()[:20]


# The FM1 disc for a run by hand: the FM4_FM1 environment variable (env.ps1's local settings: an .iso or a folder holding
# media\...), else none (--source needed); FM4ever Setup always names the folder it staged
FM1_ISO = Path(os.environ["FM4_FM1"]) if os.environ.get("FM4_FM1") else None

ENVS = OrderedDict({
    # Tokyo Circuit, FM1's \media\Tracks\Tokyo (3.6 km closed circuit, one layout). Ids above everything in use
    # (fm3track.ENV_PORTS: environments 12, 22, 63, 64; FM4_PACK_ENVS 14, 62; homespaces 36-61): environment 65,
    # track 656 (the disc's database runs to 326, the ports' to 331; FM4's newest Tracks.str also names ids up to 997,
    # 650-653 among them, so the id is one it does not name), EnvironmentTimeOfDay 40 (after Sidewinder's 39), offer
    # 4107, package 4d5309105400100b. Offer 4106 / package ...100a are Montserrat's (scripts\tracks\fm3cut.py):
    # the first Tokyo builds took them and their install replaced Montserrat's pack. Every id here is checked against
    # the registry of used ids, and listed there.
    "tokyo": {
        "fm1": "Tokyo", "fm1_ai": "tokyo", "env": "Tokyo", "env_id": 65, "track_id": 656, "etod_id": 40,
        "offer": 4107, "package": "4d5309105400100b",
        # the visibility lists from FM1's own .pvs (build_pvs)
        "fm1_vis": True,
        # FM1's 22 animated signs on FM4's filmstrip effect (ANIM_SIGNS)
        "anim_signs": True,
        # FM1's lit signs read as lit at dusk: neutral and brighter than the dusk light on FM1's class 15 / 23 meshes
        # (SIGN_GLOW and the rest of the sign constants)
        "sign_glow": True,
        # FM1's tree crowns where FM1 puts them, static cards lit by the sun (tree_pieces)
        "tree_instances": True,
        # the "Tokyo circuit" neon logo in FM1's loading picture (x0, y0, x1, y1 of its 1024 x 512; picture_logo)
        "logo_box": (384, 80, 592, 160),
        # FM1's own pit lane north of the start straight (the player's traced route; -3): FM1's
        # pit walls, tents and yellow pit line on collision kind 20 (FM4's pit-lane surface), open to the track at both
        # ends - no geometry change. Paths / boxes / triggers in fm1_tokyo_pit.json (pit_file); TrackPittingZones:
        # Suzuka's 22 m/s (80 km/h), merges (EnterFirst, EnterLast, EnterComplete) after FM4's
        # pattern [I: Alps / Suzuka, complete where pitin leaves the track, last before the entry trigger at wp 1739],
        # ExitMergeWP where pitout is back on the racing line (wp 148)
        "pit": {"paths": "fm1_tokyo_pit.json", "speed": 22.0, "merge": (1640, 1725, 1715), "exit_merge": 148},
        # the pre-race opening pan: the start straight towards the arch, pit tents on the
        # right; 10 s on screen, keys (time, x, y, z, yaw, pitch, FOV), forward = (sin yaw, -tan pitch, cos yaw) [V: FM1's
        # and FM4's track cameras aim at their road with it]
        "prerace_vista": {"seconds": 10.0, "keys": ((0.0, -196.0, 4.0, 287.0, -48.0, 3.0, 50.0),
                                                    (14.0, -214.0, 5.0, 293.0, -74.0, 4.0, 48.0))},
        "display": "FM1 environment: Tokyo Circuit",
        "thumb": "Tokyo",
        # the donor: Suzuka (Japan; the Sunset time of day)
        "donor": "Suzuka", "donor_env_id": 20, "donor_track": 37, "donor_ribbon": 0, "donor_tod": 1,
        # FM1's empty segment-profile entries (0) read as a zero target speed in FM4 (convert_ai)
        "ai_profile_zero_neutral": True,
        # every Tokyo logo from the player's file;
        # data\art\fm1tracks\tokyo\originals
        "logo_png": "originals/L_TRK_Tokyo_keyed_edit_2.png",
        "picture_png": "replacements/Tokyo_picture_f10_26241_clouds.png",
        "tunnel_light": True,
        # the streets on TEMPLATES["road"], so the cars' sun shadows land on them
        "road_shadows": True,
        # the sunlit street's lightmap lifted under a vertex colour of 1 / the lift, so a car's shadow has FM4's own strength and soft
        # edge with a stock-like ShadowColor (_ROAD_LIFT, road_lift_pages): the reference level's reach in m
        "road_sun_lift": {"radius": 10.0},
        # FM1's road paint where the sun reaches on Suzuka's road-line effect, so a car's shadow darkens the stripes too (TEMPLATES
        # "roadline")
        "road_lines_receive": True,
        # a car's shadow fades out over about 3.6 m where the street runs into a building's shade, as
        # FM4's own tracks do with the shade baked into their lightmaps, instead of stopping on the sun
        # map's line (_road_parts_fade, road_fade_pieces): the band's half-width in the sun map's 0..1
        "road_shade_fade": 0.3,
        # the buildings' sun shade baked into the street's light over the whole lap, FM4's way (Suzuka's pit
        # straight, road_bake_pieces): the street takes the cars' shadows everywhere the sun map's band and cuts
        # did, the shadow merging into the baked shade; tunnels and bridges keep today's light "colour": the
        # street about as bright on average as before the bake (renders of six spots: the bake at the trial's
        # colour gave 0.45-0.66 of today's street light), so the sun is brighter and the shade about today's level
        "road_bake": {"from": 0, "to": 100000, "colour": [0.58, 0.90, 0.68], "tunnel_ramp": 12},
        # FM1 meshes left out of the sun map (road_occluders; its sun rays and the straight-up rule): the overhead sign gantries.
        # The hairpin's (x 697-701) put a solid 15 m patch of shade where its beam and boards would throw a few narrow bands at the
        # 12-degree sun, and the road shows none of it; a car's shadow stopped on a straight line there.
        # 69 map points turn to sun, 65 of them at the hairpin; s8_roadsigns changes none. The overpass deck s2_overpass1 stays
        "road_sun_ignore": ("s9_overhead_sign1", "s8_roadsigns"),
        # m: the smaller objects, and every cut-out, stay out of the car's reflection cube
        "cube_min": 60.0,
        # the objects "cube_min" keeps out of the cube still draw in the rear-view mirror
        "mirror_pass": True,
        # the street lamps' lit lenses: just turning on at sunset, the pick of 0.3-1.2
        "street_lamps": 0.5,
        # track select's clock on a time of day above the first covers this map's corner, so the tile's clock is in the map's picture, opposite (F10 3053)
        "tile_clock": (186, 4),
        # the player's art in place of FM1 textures (texture_art): the name after FM1's last "__", the file under
        # data\art\fm1tracks\tokyo
        # the four logo boards' files are made by logo_boards from the player's FM4 files, on every build
        "texture_art": {"race_forza_sign": "boards-built/race_forza_sign.png",
                        "bldg_s5_l10_billboard": "boards-built/bldg_s5_l10_billboard.png",
                        "s4_l14_c": "boards-built/s4_l14_c.png",
                        "s5_sign_bb": "boards-built/s5_sign_bb.png",
                     "race_brakemarkr": "originals/boards/race_brakemarkr_edit.png",
                     "race_brakemarks": "originals/boards/race_brakemarks_edit.png",
                     "race_brakemarku": "originals/boards/race_brakemarku_edit.png"},
        # FM1's signs at twice the size (sharp_textures). "base": the player's art (texture_art,
        # sharp_art, the logo boards) from its pictures, every other listed sign FM1's own
        # picture enlarged 2x with Pillow's bicubic (sign_base, the base setup's patches sat
        # on): no upscaler, no patch, the same layout as the upscaled build. For 0.7.0. True:
        # every listed sign from its picture (Real-ESRGAN's), the build before that
        "sharp_signs": "base",
        # FM1's small cut-out textures (railings, windows, scaffolds, the
        # catch fence) keep their see-through texels when they are enlarged to
        # a size FM4 streams (resample_levels "cutout"); 49 drew solid before
        "cutout_alpha": True,
        # the player's edits of those pictures, at the same 2x size, in their place
        "sharp_art": {"race_startbridge": "originals/boards/race_startbridge_edit.png"},
        "length": 3622, "turns": 15,
        # FM1's lightmaps are baked dark for night (9.3a): dusk v1 from Crown Jewel's
        # Sunset light colours scaled about 2.5x and made warmer, Suzuka's bloom and
        # tone map (TrackSettings1), a warm fog [two capture rounds at the start line]
        "settings_override": {
            "LightColor": {"r": "1.550000", "g": "1.250000", "b": "0.820000"},
            "DarkColor": {"r": "0.060000", "g": "0.080000", "b": "0.120000"},
            # a car's shadow with the sunlit street lifted (road_sun_lift):, FM4's own strength (the
            # shadow 0.49-0.53 of the lit road on four F10s against Bernese Alps' 0.51): 0.6 x Suzuka's Sunset (0.254, 0.32, 0.4), green
            # lower again for the lift's green held at ROAD_LIFT_TOP 0.64 (the same cap on the road in each channel). Only the street's
            # shadow-taking effects read it [V: F10 seq-9189, PS 9183F2DD alone; the cars do not]. It was 0 (a blue-black shadow, 0.33)
            "ShadowColor": {"r": "0.152000", "g": "0.104000", "b": "0.240000"},
            "LightAmbient": {"value": "0.030000"},
            "skyScale": {"value": "0.600000"},
            # FM4's per-track crowd settings (TrackSettings <Crowds>, parsed at 0x829223A4-0x82922428:
            # lod0-3 to settings +0x2B0-0x2BC, SpriteDistance to +0x2C0; the sprite shader's c8.z is its
            # square): 3D people out to SpriteDistance, at most lod0 + .. + lod3 of them a frame (Suzuka
            # 5 / 20 / 50 / 125 = the 200 seen in the player's race), FM4's sprites beyond. Tokyo: 3D to
            # 100 m (FM4's own Laguna Seca / Catalunya / Sunset use 140 m, Road Atlanta 161 m); at most
            # 184 people in front of a line point within 100 m (crowd46h), so 250 a frame
            "Crowds": {"SpriteDistance": "100.000000", "lod3": "175.000000"},
            # FM4's bright pass takes exposed luminance over this (Suzuka's Sunset 2.249): at 2.249 no lit sign reaches it short
            # of blowing out; at 1.2 the signs' brightest parts and the brightest rooms get a soft halo, road, sky and cars
            # none
            "bloomCutoff": {"value": "1.200000"},
        },
        # the low sun (degrees; render frame, yaw from +x towards +z): Suzuka's azimuth, which puts it ahead of the
        # grid down the start straight, lower than Suzuka's 20 degrees; sets ShadowLightDirection and the sky's glow
        "sun": {"elevation": 12.0, "azimuth": -141.8},
        # the dusk sky (v1): a generated gradient on the donor's dome, sRGB 0-255 at the zenith, the
        # middle and the horizon, warmer towards the sun. clouds_wrap: the clouds' broad light wraps round the dome, so
        # no step at its seam
        "sky": {"zenith": (60, 84, 150), "middle": (122, 116, 168), "horizon": (238, 166, 124),
                "sun_horizon": (255, 196, 132), "away_horizon": (196, 142, 150), "clouds": True, "clouds_wrap": True},
        # the dusk fog (table): the donor's three directional entries, all warm; densities by trial
        "fog_override": {
            "Settings0": {"Color": {"r": "0.800000", "g": "0.590000", "b": "0.490000"},
                          "Near": {"value": "25.000000"}, "Far": {"value": "400.000000"}},
            "Settings1": {"Color": {"r": "0.660000", "g": "0.550000", "b": "0.580000"}},
            "Settings2": {"Color": {"r": "0.750000", "g": "0.580000", "b": "0.520000"}},
        },
        "map": None,
    },
})


# loose_files(cfg, src, rep, host) of each module in fm1_private\ (_private_envs): a build adds the {path under the
# pack's loose folder: bytes} each returns for its track (host: this module); none without the folder
_LOOSE_HOOKS = []


def _private_envs():
    """The entries of tracks not released yet: ENVS of each module in fm1_private\\ beside this file (a development
    folder setup never stages, scripts\\build\\stage_converter.py PRIVATE_DIRS), merged in when the folder is there, and
    its modules' loose_files (_LOOSE_HOOKS)."""
    import importlib.util
    d = Path(__file__).resolve().parent / "fm1_private"
    for p in sorted(d.glob("*.py")) if d.is_dir() else []:
        spec = importlib.util.spec_from_file_location(f"fm1_private_{p.stem}", p)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        for k, v in getattr(mod, "ENVS", {}).items():
            if k in ENVS:
                raise SystemExit(f"{p.name}: ENVS key {k!r} is already fm1env's")
            ENVS[k] = v
        if callable(getattr(mod, "loose_files", None)):
            _LOOSE_HOOKS.append(mod.loose_files)


_private_envs()

# Template objects of the donor environment (render file numbers), one per kind of FM1 surface [V: survey of
# Suzuka's 1,282 objects]: one part, one sub-mesh, its material's samplers 0 (diffuse) and 7
# (lightmap) on the model's texture list positions 0 and 1, positions 2 / 3 the donor's two shared slots. Both are
# the common static kind: instance flags 0x4 / 0xC, a kind-12 lightmap slot, passes 1-5 (slots 3-15; pass 5 is what
# an upscaler draws). The first choices (463, a 4-vertex one-off, and 173, one of the 0x8000 moving instances) worked
# too but were untypical.
TEMPLATES = {
    "opaque": {"donor": "Suzuka", "model": 108, "shader": "diff_1", "stride": 32,
               "fields": {"normal": 12, "uv0": 16, "lm": 20, "negB": 24, "T": 28}},
    "alpha": {"donor": "Suzuka", "model": 1032, "shader": "diff_opac_2_2sd", "stride": 36,
              "fields": {"normal": 12, "colour": 16, "uv0": 20, "lm": 24, "negB": 28, "T": 32}},
    # the animated signs (cfg "anim_signs"): Motegi's Panasonic sign, FM4's own moving picture, passes 1-5 as the others
    # (Suzuka has no filmstrip effect; the effect file comes from Motegi's archive, donor_archive_files)
    "film": {"donor": "Motegi", "ribbon": 0, "model": 309, "shader": "anim_diff_filmstripuv_glow_1", "stride": 24,
             "fields": {"normal": 12, "uv0": 16, "lm": 20}},
    # FM1's alpha-cut lit signs (cfg "sign_glow"): FM4's alpha-tested effect with a colour gain, c360_0.z, which
    # diff_opac_2_2sd has not; the same vertices as "alpha", and its draw state two-sided as diff_opac_2_2sd's (sign_template)
    "signalpha": {"donor": "Suzuka", "model": 149, "shader": "diff_opac_2", "stride": 36,
                  "fields": {"normal": 12, "colour": 16, "uv0": 20, "lm": 24, "negB": 28, "T": 32}},
    # the cars' overhead view under a roof (cfg "tunnel_light", overhead_pieces): Suzuka's road, pass 0 alone, its one texture
    # the lightmap in every list position (its sampler 7 reads position 2)
    "overhead": {"donor": "Suzuka", "model": 179, "shader": "road_blnd_2", "stride": 32, "pass0_only": True,
                 "fields": {"normal": 12, "uv0": 16, "lm": 20, "negB": 24, "T": 28}},
    # FM1's streets (cfg "road_shadows"): diff_1's diffuse and lightmap, and light min(albedo lerp(Dark, Light, lightmap), albedo (Dark +
    # (Light - Dark) lerp(ShadowColor, 1, shadow))), so the cars' sun shadows land on them. Its highlight at diff_1's level
    # ("ps_set": position in its constants, 3 there). No pass 0: the lap's light on the cars stays as it is
    "road": {"donor": "Suzuka", "model": 667, "shader": "barr_shad_diff_spec_1", "stride": 36, "ps_set": {4: 0.4},
             "fields": {"normal": 12, "colour": 16, "uv0": 20, "lm": 24, "negB": 28, "T": 32}},
    # FM1's road paint where the sun reaches (cfg "road_lines_receive"): Suzuka's own road lines, alpha-blended, the same shadow cap
    # as "road" [V: PS 49E644093DA8F52F's microcode, stock capture 3000]: colour = lerp(c0, diffuse, t1) x vertex colour x c1.z, then
    # min(lit, cap) as "road". Its texture list [diffuse, t1, lightmap, t2, t3, t4] (samplers 0, 1, 7, 2, 3, 4): "lightmap_pos" 2, t1
    # white ("white_pos"; Suzuka's is a dirt map laid out in its own lightmap's uv, which t1 is read with), the donor's from "donor_from"
    # 3 on. c1.z 0.65 -> 1 (FM1's paint as bright as on "alpha"), c1.w 0.5 -> 0 and c2.z (the highlight's power) 50 -> 4000: no sheen,
    # as the paint has none on "alpha" (and the lightmap gate below keeps it off too)
    "roadline": {"donor": "Suzuka", "model": 193, "shader": "rdline_blnd_spec_opac_3", "stride": 36, "ps_set": {6: 1.0, 7: 0.0, 10: 4000.0},
                 "lightmap_pos": 2, "white_pos": (1,), "donor_from": 3,
                 "fields": {"normal": 12, "colour": 16, "uv0": 20, "lm": 24, "negB": 28, "T": 32}},
}
ALPHA_TEMPLATES = ("alpha", "roadline")     # the templates whose diffuse keeps its alpha
LIFT_TEMPLATES = ("road", "roadline")       # the sunlit street's, on the lifted lightmap (cfg "road_sun_lift")


def template_wanted(key, cfg):
    """Does a track use this template: "road" with cfg "road_shadows", "roadline" with "road_lines_receive", the rest always."""
    return (key != "road" or bool(cfg.get("road_shadows"))) and (key != "roadline" or bool(cfg.get("road_lines_receive")))


def template_donor_slots(spec, tex_list):
    """The donor model's texture list positions a template keeps (the shared slots after diffuse and lightmap)."""
    return tex_list[spec.get("donor_from", 2):]
# the donor's models kept under their own numbers (Suzuka: the cone the collision objects use, the sun sphere and
# flare, four empty models, the two sky domes); FM1's objects follow
DONOR_MODELS = 9
SKY_MODEL = 8                 # Suzuka's Sunset dome (SKY_MTGI_Skydome_002): SkyboxIndex 1 and 2 both draw it
# FM1's textures take the ids right after the donor's kept ones (build_scene), dense as FM4's own are (1 .. the slot
# count). (An early load crash first blamed on high ids was the sky dome listed in the sections: build_pvs.)
FIRST_TEXTURE_ID = 0x100


# -- the FM1 disc ------------------------------------------------------------------------------------------
class Fm1Source:
    """The player's FM1 disc: an .iso read in place (scripts\\data\\xiso.py), or a folder holding media\\..."""

    def __init__(self, src):
        if not src:
            raise SystemExit("no FM1 disc: pass --source <the disc image or its extracted folder> (or set FM4_FM1)")
        self.src = Path(src)
        self._mega = None

    def read(self, rel):
        rel = rel.replace("\\", "/")
        if self.src.is_dir():
            return ci(self.src, *rel.split("/")).read_bytes()
        import xiso
        with xiso.open_file(str(self.src), rel) as f:
            return f.read()

    def mega(self):
        if self._mega is None:
            self._mega = f1.Archive("Mega.ca2", self.read("media/cabs/Mega.ca2"))
        return self._mega

    def mega_file(self, name):
        return self.mega().data(name)


# -- vertices -----------------------------------------------------------------------------------------------
def unpack_normals(words):
    """(n, 3) unit normals of Xbox NORMPACKED3 words (11:11:10)."""
    w = np.asarray(words, np.uint32)

    def sg(v, b):
        v = v.astype(np.int64)
        return np.where(v >= (1 << (b - 1)), v - (1 << b), v).astype(np.float64)
    n = np.stack([sg(w & 0x7FF, 11) / 1023.0, sg((w >> 11) & 0x7FF, 11) / 1023.0, sg((w >> 22) & 0x3FF, 10) / 511.0], 1)
    ln = np.linalg.norm(n, axis=1, keepdims=True)
    return np.where(ln > 1e-6, n / np.maximum(ln, 1e-6), np.array([[0.0, 1.0, 0.0]]))


def enc3n_array(v):
    q = np.clip(np.rint(np.clip(v, -1.0, 1.0) * 511), -511, 511).astype(np.int64) & 0x3FF
    return (q[:, 0] | (q[:, 1] << 10) | (q[:, 2] << 20)).astype(">u4")


def face_normals(pos, tris, n):
    """Per-vertex normals from the triangles (FM1 meshes without a normal field)."""
    acc = np.zeros((n, 3))
    t = np.asarray(tris, np.int64).reshape(-1, 3)
    if len(t):
        g = -np.cross(pos[t[:, 1]] - pos[t[:, 0]], pos[t[:, 2]] - pos[t[:, 0]])     # FM1's order faces the other way
        for k in range(3):
            np.add.at(acc, t[:, k], g)
    ln = np.linalg.norm(acc, axis=1, keepdims=True)
    return np.where(ln > 1e-9, acc / np.maximum(ln, 1e-9), np.array([[0.0, 1.0, 0.0]]))


# FM1 vertex layouts by the material word's low byte (the shader / vertex format id) and record length
# [V, per class the uv ranges, the normal test and the lightmap test]: (normal offset or None,
# uv0 offset, lightmap uv offset or None)
LAYOUTS = {
    (6, 28): (12, 16, 20), (14, 28): (12, 16, 20), (13, 28): (12, 16, 20), (11, 28): (12, 16, 20),
    (10, 28): (12, 16, 24),          # the road: three uv sets, the lightmap in the third slot / set
    (1, 24): (12, 16, None), (15, 24): (12, 16, None), (16, 24): (12, 16, None),
    (18, 28): (None, 12, 16),        # street lights, subway: no normal field, two uv sets
    # animated signs: 32-byte records, float normal at 12, float uv at 24 (mesh_arrays)
    (23, 24): (12, 24, None),
    # retaining walls with a grime mask: 32-byte vertices, the tiling uv at 16 (a copy at 20), a 0..1 mask set at 24, the
    # lightmap uv at 28; the record's four texture slots are the diffuse, a black sheet, the grime alpha and the
    # lightmap: the diffuse and the lightmap are drawn, the grime blend is not [V, FM1 track-port notes 3.1]
    (9, 32): (12, 16, 28),
}


# cfg "fm1_uv_scale": the pack's `texcoordscale` (su, sv) is the uv range its signed 16-bit coordinates span: uv =
# (s16 + 32768) x scale / 65536 [V, FM1 track-port notes 10.6]. Most FM1 packs have about (127-128, 127-128),
# within 1 % of the / 512 the converter has always used (Tokyo 126.98 / 127.83: its build keeps / 512, built); one
# with 120.65 has every u 6 % too long under / 512: lightmap charts past 1.0 on 64 % of its lightmapped meshes (1 %
# with the scale), tree sheets to 1.06, and the parked cars' paint sampled from the next car on a shared atlas sheet.
# (su / 65536, sv / 65536) per FM1 unit when on, else None (set by build_scene)
_UV_SCALE = None


def fm1_uv(raw_s16):
    """(n, 2) uv of (n, 2) raw signed 16-bit FM1 coordinates: / 512, or the pack's texcoordscale (cfg "fm1_uv_scale")."""
    a = raw_s16.astype(np.float64) + 32768
    return a / f1.UV_DIV if _UV_SCALE is None else a * np.array(_UV_SCALE)


def mesh_arrays(m):
    """(positions FM4 frame (n, 3), normals (n, 3), uv0 (n, 2), lightmap uv (n, 2) or None, triangles list,
    strip indices or None) of an FM1 surface mesh."""
    vb, s, idx = m.blocks()
    n = len(vb) // s
    raw = np.frombuffer(vb, np.uint8).reshape(n, s)
    pos = raw[:, :12].copy().view("<f4").reshape(n, 3).astype(np.float64)
    lay = LAYOUTS.get((m.material & 0xFF, m.length))
    if lay is None:
        raise ValueError(f"no vertex layout for class {m.material & 0xFF} / record {m.length}")
    no, uo, lo = lay
    tris = m.triangles(idx)
    if (m.material & 0xFF) == 23 and s == 32:
        nrm = raw[:, 12:24].copy().view("<f4").reshape(n, 3).astype(np.float64)
        uv0 = raw[:, 24:32].copy().view("<f4").reshape(n, 2).astype(np.float64)
        pos[:, 2] *= -1
        nrm[:, 2] *= -1
        return pos, nrm, uv0, None, tris, (list(idx) if m.kind == "strip" else None)
    if no is not None and s >= no + 4:
        nrm = unpack_normals(raw[:, no:no + 4].copy().view("<u4").reshape(n))
    else:
        nrm = face_normals(pos, tris, n)
    uv0 = fm1_uv(raw[:, uo:uo + 4].copy().view("<i2").reshape(n, 2))
    lm = None
    if lo is not None and s >= lo + 4:
        lm = fm1_uv(raw[:, lo:lo + 4].copy().view("<i2").reshape(n, 2))
    # FM1's mesh frame to FM4's render frame: z mirrored
    pos[:, 2] *= -1
    nrm[:, 2] *= -1
    strip = list(idx) if m.kind == "strip" else None
    return pos, nrm, uv0, lm, tris, strip


# -- render objects on templates ---------------------------------------------------------------------------
class Template:
    def __init__(self, key, data, inst_rec, model_rec):
        self.key = key
        self.spec = TEMPLATES[key]
        self.data = data
        P = tm.parse(data)
        if len(P) != 1 or len(P[0]["subs"]) != 1:
            raise SystemExit(f"template {key}: {len(P)} parts, not one part with one sub-mesh")
        self.part = P[0]
        self.sub = P[0]["subs"][0]
        if self.part["stride"] != self.spec["stride"]:
            raise SystemExit(f"template {key}: stride {self.part['stride']}, expected {self.spec['stride']}")
        mats, names, _e = rc.materials(data)
        self.shader = mats[self.sub["mat_index"]]["shader"]
        if self.shader.lower() != self.spec["shader"]:
            raise SystemExit(f"template {key}: shader {self.shader}, expected {self.spec['shader']}")
        self.samplers = mats[self.sub["mat_index"]]["samplers"]
        self.ps = mats[self.sub["mat_index"]]["ps"]
        if self.spec.get("ps_set"):
            vals = list(struct.unpack(f">{len(self.ps) // 4}f", self.ps))
            for k, v in self.spec["ps_set"].items():
                vals[k] = v
            new_ps = struct.pack(f">{len(vals)}f", *vals)
            if data.count(self.ps) < 2:
                raise SystemExit(f"template {key}: its constants are not in its draw blocks")
            self.data = data = data.replace(self.ps, new_ps)
            self.ps = new_ps
        drop = TEMPLATE_DROP_SLOTS + tuple(int(t[5:]) for t in os.environ.get("FM1ENV_TEST", "").split(",")
                                           if t.startswith("drop="))
        if self.spec.get("pass0_only"):
            drop = tuple(range(3, 21))
            model_rec = ([],) + tuple(model_rec[1:])
        if drop:
            # pass slots left empty (FM4 tolerates an empty pass slot)
            e, h, ents = rc.split_post(data)
            ents = [None if k in drop else x for k, x in enumerate(ents)]
            self.data = data = rc.assemble_post(data[:e], h, ents)
            P = tm.parse(data)
            self.part, self.sub = P[0], P[0]["subs"][0]
        self.inst_rec = inst_rec
        self.model_rec = model_rec          # (tex, shaders, matrix, extents) of the donor's model


TEMPLATE_DROP_SLOTS = ()


def template_ps(t, values):
    """A copy of template `t` with pixel constants (positions in its material's float list) set to `values` {position: value}."""
    vals = list(struct.unpack(f">{len(t.ps) // 4}f", t.ps))
    for k, v in values.items():
        vals[k] = v
    new_ps = struct.pack(f">{len(vals)}f", *vals)
    if t.data.count(t.ps) < 2:
        raise SystemExit(f"template {t.key}: its constants are not in its draw blocks")
    u = copy.copy(t)
    u.data = t.data.replace(t.ps, new_ps)
    u.ps = new_ps
    u.part, u.sub = (lambda P: (P[0], P[0]["subs"][0]))(tm.parse(u.data))
    if hasattr(u, "no_cube"):
        del u.no_cube
    return u


_BOX_SERIAL = 0


def no_cube(t):
    """Template `t` with pass 1 empty (_CUBE_DROP; without cfg "mirror_pass" pass 2 too): what draws on it stays out of the car's
    reflection cube, the main view as it was."""
    v = getattr(t, "no_cube", None)
    if v is None:
        v = copy.copy(t)
        if not t.spec.get("pass0_only"):
            e, h, ents = rc.split_post(t.data)
            v.data = rc.assemble_post(t.data[:e], h, [None if k in _CUBE_DROP else x for k, x in enumerate(ents)])
            v.part, v.sub = (lambda P: (P[0], P[0]["subs"][0]))(tm.parse(v.data))
        t.no_cube = v
    return v


def in_cube(t, pos):
    """Does an object on `t` at `pos` draw into the reflection cube (cfg "cube_min")? Big opaque objects do, and the tunnel."""
    p = np.asarray(pos, float)
    if not len(p):
        return False
    if _TUNNEL_LAMPS is not None and len(_TUNNEL_LAMPS):
        d = np.linalg.norm(_TUNNEL_LAMPS - (p.max(0) + p.min(0)) / 2, axis=1)
        if d.min() < CUBE_TUNNEL and p[:, 1].max() <= _TUNNEL_LAMPS[int(d.argmin())][1] + 3.0:
            return True
    return float((p.max(0) - p.min(0)).max()) >= _CUBE_MIN and (t.spec is TEMPLATES.get("opaque") or t.spec is TEMPLATES.get("road"))


def build_object(t, name, pos, nrm, uv0, lm, prim, idx, tri_list, colour=None):
    """FM4 render object bytes on template `t`: the template's header (world box set), one part (box, name,
    vertices in the template's format), the template's sub-mesh record (primitive, uv box set) with these
    indices, the template's tail patched for the geometry (rmb_convert.patch_tail). `colour`: (n, 4) vertex colour
    bytes for a template with that field (else white)."""
    if _CUBE_MIN and not in_cube(t, pos):
        t = no_cube(t)
    d = t.data
    p, s = t.part, t.sub
    st = t.spec["stride"]
    fl = t.spec["fields"]
    n = len(pos)
    if n >= 0xFFFF:
        raise ValueError(f"{name}: {n} vertices, more than one part takes")
    lmuv = lm if lm is not None else np.full((n, 2), 0.5)
    allv = np.concatenate([uv0, lmuv])
    lo, hi = allv.min(0), allv.max(0)
    # the box a little wider, by a step of its own per object, so no two objects' compiled tails are byte-identical
    # (the box is copied into the draw blocks); the coordinates are encoded against this box, so nothing moves
    global _BOX_SERIAL
    _BOX_SERIAL += 1
    grow = 1.0 + 1e-5 * (_BOX_SERIAL % 4096 + 1)
    box = (float(lo[0]), float(lo[1]), float(max(hi[0] - lo[0], 1e-4) * grow), float(max(hi[1] - lo[1], 1e-4) * grow))

    def enc_pair(uv):
        q = np.rint((uv - [box[0], box[1]]) / [box[2], box[3]] * 65535)
        return np.clip(q, 0, 65535).astype(">u2", order="C").view(np.uint8).reshape(n, 4)
    raw = np.zeros((n, st), np.uint8)
    raw[:, 0:12] = pos.astype(">f4").view(np.uint8).reshape(n, 12)
    raw[:, fl["normal"]:fl["normal"] + 4] = enc3n_array(nrm).view(np.uint8).reshape(n, 4)
    if "colour" in fl:
        # (cfg "road_sun_lift": the "road" template's pieces carry 1 / g, road_lift_pages; bytes A, R, G, B)
        raw[:, fl["colour"]:fl["colour"] + 4] = 0xFF if colour is None else colour
    raw[:, fl["uv0"]:fl["uv0"] + 4] = enc_pair(uv0)
    raw[:, fl["lm"]:fl["lm"] + 4] = enc_pair(lmuv)
    if "T" in fl:
        # the tangent frame from the decoded (quantised) uv0, as FM4 has it (rmb_convert.tangents)
        q = raw[:, fl["uv0"]:fl["uv0"] + 4].copy().view(">u2").reshape(n, 2).astype(float) / 65535
        uvq = q * [box[2], box[3]] + [box[0], box[1]]
        T, B = rc.tangents(pos, nrm, uvq, tri_list)
        raw[:, fl["negB"]:fl["negB"] + 4] = enc3n_array(-B).view(np.uint8).reshape(n, 4)
        raw[:, fl["T"]:fl["T"] + 4] = enc3n_array(T).view(np.uint8).reshape(n, 4)
    mn, mx = pos.min(0), pos.max(0)
    c, h = (mn + mx) / 2, (mx - mn) / 2
    out = bytearray(d[:0x78])
    struct.pack_into(">4f4f", out, 0x04, *mn, 0.0, *mx, 0.0)
    out += struct.pack(">I4f4f4fI", 1, *c, 0.0, *(-h), 0.0, *h, 0.0, 1)
    nm = name.encode("latin-1")[:63]
    out += struct.pack(">I", len(nm)) + nm + struct.pack(">3I", 2, n, st) + raw.tobytes()
    out += d[p["vstart"] + p["count"] * st:s["at"]]
    rec = bytearray(d[s["at"]:s["c0_at"] + 16])
    struct.pack_into(">I", rec, s["prim_at"] - s["at"], prim)
    struct.pack_into(">4f", rec, s["c0_at"] - s["at"], *box)
    out += rec + struct.pack(">3I", 3, len(idx), 2) + struct.pack(f">{len(idx)}H", *idx)
    tail = bytearray(d[p["end"]:])
    rc.patch_tail(tail, [("draw", len(s["idx"]), s["prim"], len(idx), prim),
                         ("fetch", p["count"] * st // 4, n * st // 4),
                         ("c0", struct.pack(">4f", *s["box"]), struct.pack(">4f", *box))])
    return bytes(out) + bytes(tail), (mn, mx)


# -- textures ----------------------------------------------------------------------------------------------
def _hf():
    sys.path.insert(0, str(ROOT / "scripts" / "homespace"))
    import homespace_floor as hf
    return hf


# FM4's format words for its streamed colour textures [V: Suzuka's 2,902 .bix, by slot kind]: DXT1 / DXT5 with the
# gamma bits (0x7F00) set, endian 8in16; its lightmaps (kind 12) are the same DXT1 word
FORMAT_WORD = {"DXT1": 0x1A207F52, "DXT5": 0x1A207F54}


def dxt5_to_dxt1(level):
    """A DXT5 level's colour blocks as DXT1 blocks, the same colours: DXT5 colour blocks are always four-colour;
    DXT1 reads c0 <= c1 as three colours and transparent, so such blocks get c0 / c1 swapped (indices 0 <-> 1,
    2 <-> 3), and blocks with c0 == c1 (one colour) index 3 -> 0."""
    b = np.frombuffer(level, np.uint8).reshape(-1, 16)[:, 8:].copy()
    c0 = b[:, 0].astype(np.uint16) | (b[:, 1].astype(np.uint16) << 8)
    c1 = b[:, 2].astype(np.uint16) | (b[:, 3].astype(np.uint16) << 8)
    bits = b[:, 4:8].copy().view("<u4").reshape(-1)
    idx = (bits[:, None] >> (2 * np.arange(16, dtype=np.uint32))[None, :]) & 3
    swap = c0 < c1
    same = c0 == c1
    idx = np.where(swap[:, None], idx ^ 1, idx)
    idx = np.where(same[:, None] & (idx == 3), 0, idx)
    nc0, nc1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    nbits = (idx.astype(np.uint32) << (2 * np.arange(16, dtype=np.uint32))[None, :]).sum(1).astype("<u4")
    out = np.zeros((len(b), 8), np.uint8)
    out[:, 0], out[:, 1] = nc0 & 0xFF, nc0 >> 8
    out[:, 2], out[:, 3] = nc1 & 0xFF, nc1 >> 8
    out[:, 4:8] = nbits.view(np.uint8).reshape(-1, 4)
    return out.tobytes()


# Streamed texture sizes FM4 itself ships, whose file layout bix_template reproduces exactly [over every FM4
# track's streamed .bix (129 sizes), the header's mip count, total and base size equal ours for every size
# with both sides >= 64; FM4 streams nothing smaller (resident 32-pixel copies and atlas tiles only), no 64
# x 64, and its sizes with a 32-pixel side are laid out differently from ours]. FM1's smaller textures are
# resampled up to such a size (bilinear: the same picture, more texels; not an upscale of detail).
MIN_SIDE, MIN_LONG = 64, 128


def safe_size(w, h):
    w2, h2 = max(w, MIN_SIDE), max(h, MIN_SIDE)
    if max(w2, h2) < MIN_LONG:
        if w2 >= h2:
            w2 = MIN_LONG
        else:
            h2 = MIN_LONG
    return w2, h2


def resample_levels(fmt, w, h, levels, w2, h2, alpha, cutout=False):
    """Linear DXT levels of a texture resampled from w x h to w2 x h2 (bilinear, wrapping), re-encoded (DXT1, or DXT5
    when `alpha`) with box-filtered mips. `cutout`: a DXT1 drawn alpha-tested keeps its 1-bit alpha (cut at 128, every
    level encode_dxt1a, as the alpha-tested atlas pages); without it DXT1 is re-encoded four-colour and its see-through
    texels draw solid (cfg "cutout_alpha")."""
    hf = _hf()
    img = np.frombuffer(f1.decode_dxt(levels[0], w, h, fmt), np.uint8).reshape(h, w, 4).astype(np.float64)
    ys = (np.arange(h2) + 0.5) * h / h2 - 0.5
    xs = (np.arange(w2) + 0.5) * w / w2 - 0.5
    y0, x0 = np.floor(ys).astype(int), np.floor(xs).astype(int)
    fy, fx = (ys - y0)[:, None, None], (xs - x0)[None, :, None]
    g = lambda yy, xx: img[np.mod(yy, h)][:, np.mod(xx, w)]
    out = (g(y0, x0) * (1 - fy) * (1 - fx) + g(y0, x0 + 1) * (1 - fy) * fx
           + g(y0 + 1, x0) * fy * (1 - fx) + g(y0 + 1, x0 + 1) * fy * fx)
    mips = max(w2, h2).bit_length()
    if cutout and fmt == "DXT1" and not alpha:
        out[..., 3] = np.where(out[..., 3] >= 128, 255.0, 0.0)
        return "DXT1", [encode_dxt1a(lv) for lv in hf.mip_chain(out, mips)]
    code = 20 if alpha else 18
    return ("DXT5" if alpha else "DXT1"), [hf.encode_level(code, lv) for lv in hf.mip_chain(out, mips)]


def bix_pair(fmt, w, h, levels):
    """(.bix, _B.bix) of linear DXT levels (base first, down to 1 x 1) in FM4's streamed-texture form."""
    hf = _hf()
    fw = FORMAT_WORD[fmt]
    t = hf.bix_template({"fw": fw, "format": fw & 0x3F, "endian": (fw >> 6) & 3}, w, h)
    if len(levels) != t["mips"]:
        raise ValueError(f"{w}x{h}: {len(levels)} levels, the layout has {t['mips']}")
    lv = [(max(1, w >> k), max(1, h >> k), bytes(levels[k])) for k in range(t["mips"])]
    return hf.write_bix(t, lv)


def level_mean(fmt, w, h, levels):
    """Mean RGB (0-255) of a texture, from its level of about 4 x 4."""
    k = min(len(levels) - 1, max(0, int(math.log2(max(w, h))) - 2))
    lw, lh = max(1, w >> k), max(1, h >> k)
    rgba = f1.decode_dxt(levels[k], lw, lh, fmt)
    a = np.frombuffer(rgba, np.uint8).reshape(-1, 4)[:, :3].astype(float)
    return a.mean(0)


def solid_levels(w, h, rgb):
    """Linear DXT1 levels of a texture of one colour."""
    hf = _hf()
    out, lw, lh = [], w, h
    while True:
        img = np.zeros((lh, lw, 4))
        img[..., :3] = rgb
        img[..., 3] = 255
        out.append(hf.encode_level(18, img))
        if lw == 1 and lh == 1:
            return out
        lw, lh = max(1, lw // 2), max(1, lh // 2)


# -- the scene: FM1's meshes grouped into FM4 objects --------------------------------------------------------
# Meshes not drawn in this pass, by name / class: FM1's occluders are invisible culling geometry;
# its sky box (a night star dome) gives way to the donor's dusk dome; the flat shadow quads under the generic
# buildings (class 7) need blending FM4's opaque / alpha-tested templates do not have; the train bridge's lines are
# position-only.
SKIP_NAMES = ("occluder",)
# FM1's unlit meshes (no lightmap): lit signs, lamps and tunnel lights read fully bright (white lightmap), the rest
# (fences, sensors, crowds, leaves) a dusk grey
BRIGHT_CLASSES = (15, 23)
GREY_LIGHTMAP = (140, 140, 140)
# trees without cfg "tree_instances": FM1's leaf-card prototypes on their trunks, each crown on its trunk's top at the
# stills' scale (A - B scaled 0.022, cards 0.28), a guess that 11 replaces [I]
TREE_TRUNK = ((r"^aspen_tree_(\d+)$", r"aspen_trunk\1"), (r"^alder_(\d+)$", r"aspentrunk_\1"),
              (r"^birch_(\d+)$", r"birch_trunk_\1"), (r"^poplar_(\d+)$", r"poplartrunk_\1"),
              (r"^poplar_ver(\d)_(\d+)$", r"poplar_ver\1_trunk_\2"), (r"^s3_tree(\d+)$", r"s3_trunk_\1"),
              (r"^s6_tree_(\d+)$", r"s6_trunk\1"))
TREE_OFFSET_SCALE, TREE_CARD_SCALE = 0.022, 0.28
# cfg "tree_instances": each crown where FM1 puts it, from the record's instance data (fm1track.
# tree_instance) [V]. FM1's cards turn to the camera in its vertex shader; FM4's tree effects are static, so each card
# stays as FM4's own tree cards do: facing a point of the AI line TREE_FACE_BACK m before the tree (the way it is seen
# from the road), within a random yaw / tilt in degrees, so a crown stays full from the road and is not flat from aside.
# A card's half size = FM1's dx, dy x the instance scale x TREE_CARD_SCALE_FM1 [V: 0x1E3690]. FM1's fixed branch quads
# (dx = dy = 0) keep their corners. Light: a generated ramp in the lightmap slot (TREE_LIGHT, tree_light_image), lighter
# towards the sun and the top of the crown, darker inside, between TREE_SHADE and TREE_LIT of the lightmap range
# (mean about GREY_LIGHTMAP) [I: FM4's tree effect shades its cards by the sun in the vertex shader]
TREE_CARD_SCALE_FM1 = 20.0
TREE_FACE_BACK, TREE_YAW, TREE_TILT = 30.0, 35.0, 15.0
TREE_SHADE, TREE_LIT, TREE_INNER = 0.34, 0.86, 0.72
TREE_LIGHT = ("treelight",)
TREE_LIGHT_LEVELS, TREE_LIGHT_H = 64, 64
# Meshes are grouped into objects per 300 m tile and diffuse texture, their lightmaps packed into the tile's atlas
# pages (FM1 has one lightmap per object; one FM4 object per lightmap and diffuse made 4,069 objects)
TILE = 300.0
# Coplanar layers. FM1 draws many surfaces as layers on one plane: a facade and its alpha-cut window / sign overlay
# (class 14), lit signs (15), road lines (11) on the road. FM1 itself keeps them apart, a median 1.9 cm (road lines
# 1.1 cm over the road), and our renderer computes depth exactly, so the geometry stays where FM1 has it: moving
# whole meshes 3-15 cm off their plane opened the joins with their neighbours (49,718 shared vertices pulled apart) and
# made the road paint slabs (review). Only the overlays that really lie on another
# surface closer than OVERLAY_GAP move, by OVERLAY_NUDGE along their face (overlay_nudges). Where the overlay shares
# vertices with other meshes it stays whole, except a pair seen to fight (OVERLAY_FIGHTS) lying exactly on its base
# (under OVERLAY_EXACT): its triangles on the base move, on vertices of their own, so no join opens (layer_fixes; the
# traffic sign left of the Sparco bridge flickered). Needed separation: the depth noise is
# about 1e-6 of the distance (0.3 mm at 300 m), so 4 mm holds to about 4 km.
OVERLAY_GAP, OVERLAY_NUDGE, OVERLAY_TOUCH, OVERLAY_EXACT = 0.005, 0.004, 0.06, 1e-4
# the exact overlays seen to fight (top, base): the traffic sign left of the Sparco bridge, 84 triangles of
# `trafficlight4cluster09b` 2.7e-6 m on `traffic_sign04`
OVERLAY_FIGHTS = {("trafficlight4cluster09b", "traffic_sign04")}
# alpha-tested meshes FM1 builds with back-to-back copies of a triangle (the same corners, facing
# opposite ways): FM4's alpha template draws both sides, so each copy shows from either side on the
# same plane and they fight. Each copy moves OVERLAY_NUDGE / 2 along its own front on vertices of its
# own (layer_fixes), so from either side the copy facing the camera is in front. The back straight's
# spiral-staircase building, 278 pairs in its two alpha meshes (flickering again on out28)
BACK_TO_BACK_FIGHTS = {"s2_r22_building"}
# room interiors whose added back faces (scene_groups draws FM1's rooms from both sides) lie exactly on a facade panel
# FM1 laid on the same plane, facing the same way, and fought it: their back faces sit OVERLAY_NUDGE further in. The
# office tower behind the Sparco banner, `s6_r1_int` triangle 89 on `s6_r1` 192
INTERIOR_FIGHTS = {"s6_r1_int"}
# FM1's ISETAN drum (the ring band `s4_r1_signs_anim2` on the round building) has no underside: from
# below its base the camera saw the sky through the ring (its inside faces away) between the band and
# the roof. A flat grey underside at the band's foot, facing down, is an addition FM1 does not have.
DRUM_CAPS = {"s4_r1_signs_anim2"}
# FM1 textures whose surfaces get back faces (scene_groups): the tunnel's walls, ceiling and lower panels
TWO_SIDED_TEX = r"tunnel_(wall|top|lower)"
# the backing behind FM1's alpha-cut facades (scene_groups): flush, 2.5 cm behind the facade, two-sided, dark glass;
# where a room covers only part of a backed window triangle that part shows dark glass (FM1 at night showed black)
BACKING_FLUSH, BACKING_REACH, BACKING_NEAR = 0.025, 25.0, 6.0
BACKING_ROOM_MIN = 0.01        # a surface this far (m) or more behind a window triangle counts as its room (backing_depths)
BACKING_SKIP = r"sign|billboard|_bb\d|clock|scaff|fence|rail|tent|tree|grandstand|bleacher|terrain|bridge|hedge|crowd"
# besides class 14, FM1's alpha-cut buildings in the common class 6 (`bldg_s4_l16`, `s1_r1_interior`)
BACKING_BUILDING = r"^bldg_|^s\d+_?[lr]x?\d+|building"
# big facade triangles whose few windows the 15-point hole test misses (backing_depths), listed by ((FM1
# name, mesh index): seed triangles): each seed and the coplanar triangles joined to it by edges are
# tested texel by texel and, where nothing is close behind, backed in the shared, mitred backing (edge to
# edge with their neighbours; a backing on vertices of its own left a hairline along the diagonal).
# `s7_l3` 259: the tower's upper corner window showed a triangle of sky beside its backed twin 258 (photo
# 31, F10 31581). 1: the annex's left side face (photo 32), its strip's other half a fan of slivers (0,
# 10, ...): backed by the choice, although FM1 shows the far city through those windows. (s7_l3's
# backings must be listed with its facade, LANDMARK_WHOLE: in a tile's backing object, listed without the
# facade, 259's backing turned the start straight's lone dark triangle into a dark rectangle, out33.)
BACKING_DENSE = {("s7_l3", 1941): (1, 259)}
BACKING_DENSE_MAX = 40            # triangles a seed's fill may test
# facades (FM1 mesh names) whose corners showed light slits (backing_depths): an unbacked triangle round a corner from a
# backed one is backed in the shared backing (s7_l3's corner by the annex, F10 28548 / photo 36), and windows with a room
# close behind get a second backing BACKING_ROOM_BEHIND m behind the deepest room, where a room ends short of the corner
# (the subway-corner building's left edge, photo 37). Their backings sit straight behind each face up to its corner
# (face_backing, no mitre: the mitred backing ended its depth short of a convex corner and the slits were rays past that
# end, out38). Not `s5_l17_bldg` (out38 / out39): its
# left edge is an open end (no side face behind the last window column), so the rays pass beside any backing, and its
# face backings hid the confirmed subway-corner rooms (audit "hidden" behind FM1 surfaces at the subway pose 11 -> 197).
BACKING_CORNERS = {"s7_l3"}
# open ends of window facades ((FM1 name, mesh index): the triangle at that end): FM1's side wall
# there is one-sided, facing out, so a ray through the last window column passed its back and
# showed the sky beside the room (the subway-corner building's left edge). The facade is continued
# round the corner instead: an end wall along the corner line, END_WALL_DEPTH m into the building,
# facing in, OVERLAY_NUDGE inside the side wall's plane, carrying the facade's own window texture
# (its uv carried on past the corner, triangle by triangle), opaque so it closes the gap. An
# addition; no backing on the facade, which hid this building's confirmed rooms (out38 / out39)
END_WALLS = {("s5_l17_bldg", 1986): (26, 58), ("s5_l17_bldg", 1985): (0, 17)}   # (the west face's north ends:
#                                                         1986 58, F10 142638's slits; 1985 17, photo 40's open end)
END_WALL_DEPTH = 0.6
# window facades ((FM1 name, mesh index): faces by outward normal) whose rooms stop short of the window edges: the room
# carried on behind them (room_fill; the subway-corner building's west face, F10 142638)
# and the shop's west windows behind the subway entrance, whose picture panels stop either side of a pillar (F10
# 22687 / 26320, photos 39 / 40), and the first floor above the shop, whose picture stopped short of the pillar too
# (F10 27622, photo 41). Value: (faces, lowest window to fill (m))
ROOM_FILL = {("s5_l17_bldg", 1986): (((-1.0, 0.0, 0.07),), -1e9),
             ("s5_l17_bldg", 1985): (((-1.0, 0.0, 0.07),), -1e9)}
# each room rectangle also reaches this far past its own windows along the face (within the face's windows), so the
# rectangles of two panels meet behind a pillar between them
ROOM_FILL_MARGIN = 1.5


def room_fill(pos, nrm, tris, room_of, faces, from_y=-1e9):
    """ROOM_FILL: behind the windows of the facade faces `faces` (their outward normals) whose room (FM1's
    interior picture) is close behind, one rectangle in the room's texture over the footprint of all
    those windows, parallel to the room's plane and OVERLAY_NUDGE behind every room surface found, so
    the room goes on edge to edge where its picture stops short of a window's edge and the dark panes
    beside it (seen at an angle a ray passed the picture's edge and went on behind the panes). uv
    extended affinely from the room triangle. {room mesh index: (positions, normals, uv0, triangles)}."""
    groups, face_pts = {}, {}
    for tt in tris:
        tt = list(tt)
        g = np.cross(pos[tt[1]] - pos[tt[0]], pos[tt[2]] - pos[tt[0]])
        if np.linalg.norm(g) < 1e-6:
            continue
        f = g / np.linalg.norm(g)
        if f @ nrm[tt].sum(0) < 0:
            f = -f
        face = next((fc for fc in faces if f @ np.asarray(fc) / np.linalg.norm(fc) > 0.99), None)
        if face is None or pos[tt, 1].min() < from_y:
            continue
        face_pts.setdefault(face, []).extend(pos[tt])
        room = room_of(pos[tt].mean(0), -f)
        if room is None:
            continue
        ri, rp, ruv, _rall = room
        nr = np.cross(rp[1] - rp[0], rp[2] - rp[0])
        if np.linalg.norm(nr) < 1e-9 or abs(f @ nr) < 0.5 * np.linalg.norm(nr):
            continue
        nr = nr / np.linalg.norm(nr)
        # one rectangle per room plane (rooms 0.3-0.8 m deeper on the ground floor get their own)
        ent = groups.setdefault((ri, face, round(float(rp[0] @ nr), 1)),
                                {"ri": ri, "rp": rp, "ruv": ruv, "f": f, "nr": nr, "win": [], "room": [], "face": face})
        ent["win"].extend(pos[tt])
        ent["room"].extend(rp)
    out = {}
    for ent in groups.values():
        rp, ruv, nr, f = ent["rp"], ent["ruv"], ent["nr"], ent["f"]
        fn = f @ nr

        def behind(v):                  # how far behind the reference plane, along -f, a point lies
            return float(((rp[0] - v) @ nr) / fn) if abs(fn) > 1e-9 else 0.0
        shift = max(0.0, max(behind(v) for v in ent["room"])) + OVERLAY_NUDGE
        # the windows' corners on the reference plane, moved `shift` further in
        Q = np.array([v - f * (((v - rp[0]) @ nr) / fn + shift) for v in ent["win"]])
        hz = np.cross([0.0, 1.0, 0.0], nr)
        if np.linalg.norm(hz) < 1e-6:
            continue
        hz /= np.linalg.norm(hz)
        up = np.cross(nr, hz)
        o = Q.mean(0)
        a_, b_ = (Q - o) @ hz, (Q - o) @ up
        # ROOM_FILL_MARGIN further along the face either side, within the extent of the face's windows
        fa = (np.array(face_pts[ent["face"]]) - o) @ hz
        a0, a1 = max(a_.min() - ROOM_FILL_MARGIN, fa.min()), min(a_.max() + ROOM_FILL_MARGIN, fa.max())
        a0, a1 = min(a0, a_.min()), max(a1, a_.max())
        e1, e2 = rp[1] - rp[0], rp[2] - rp[0]
        G = np.array([[e1 @ e1, e1 @ e2], [e1 @ e2, e2 @ e2]])
        P, U = [], []
        for x, y in ((a0, b_.min()), (a1, b_.min()), (a1, b_.max()), (a0, b_.max())):
            q = o + hz * x + up * y
            w = q + f * shift - rp[0]           # its texel: the matching point of the room's own plane
            bu, bv = np.linalg.solve(G, [w @ e1, w @ e2])
            P.append(q); U.append(ruv[0] + bu * (ruv[1] - ruv[0]) + bv * (ruv[2] - ruv[0]))
        T = []
        for a, b, c in ((0, 1, 2), (0, 2, 3)):
            q_ = np.cross(P[b] - P[a], P[c] - P[a])
            T.append((a, b, c) if q_ @ f >= 0 else (a, c, b))
        Pa, Ua, Na = np.array(P), np.array(U), np.tile(f, (4, 1))
        if ent["ri"] in out:
            P0, N0, U0, T0 = out[ent["ri"]]
            n = len(P0)
            out[ent["ri"]] = (np.vstack([P0, Pa]), np.vstack([N0, Na]), np.vstack([U0, Ua]),
                              T0 + [(a + n, b + n, c + n) for a, b, c in T])
        else:
            out[ent["ri"]] = (Pa, Na, Ua, T)
    return out


def _room_behind(S, mesh_of, p, d, skip):
    """The room close behind a facade point (end_wall): the first opaque surface facing the ray from `p` along `d`
    within BACKING_NEAR whose mesh is an interior (name), as (mesh index, its triangle's corners, their uv, all the
    mesh's positions), or None. `S`: scene_triangles."""
    lo_, hi_ = p - BACKING_NEAR, p + BACKING_NEAR
    sel = S["opq"] & ((S["N"] * d).sum(1) < 0) & (S["idx"] != skip) & np.all((S["hi"] >= lo_) & (S["lo"] <= hi_), axis=1)
    g = np.nonzero(sel)[0]
    if not len(g):
        return None
    t, j = _ray_hit(p[None], d, S["V0"][g], S["E1"][g], S["E2"][g], tmin=BACKING_ROOM_MIN)
    if j[0] < 0 or t[0] > BACKING_NEAR:
        return None
    gi = int(g[j[0]])
    mi = int(S["idx"][gi])
    m = mesh_of[mi]
    if not re.search(r"int(win|erior)?s?(\d|_|$)", m.name.lower()):
        return None
    first = int(np.nonzero(S["idx"] == mi)[0][0])
    rpos, rnrm, ruv, rlm, rtris, rstrip = mesh_arrays(m)
    rt = list(rtris[gi - first])
    return mi, rpos[rt], ruv[rt], rpos


def end_wall(pos, nrm, uv0, tris, k, room_of=None):
    """The end wall at triangle `k`'s vertical edge (END_WALLS): for each triangle of the mesh in `k`'s plane with a
    vertical edge on that corner line (a floor), a quad over the edge's height behind the facade, facing the
    facade's own side of the corner. Where `room_of(point, direction)` finds that floor's room (FM1's lit
    interior picture) close behind, the wall reaches the room's plane and carries the room's texture (its uv
    continued past the corner), and the room's plane is carried on to the corner line: the window behind the
    last column shows the room, not black. Elsewhere it is END_WALL_DEPTH deep with the facade's own texture.
    {texture source (room mesh index, or None = the facade's): (positions, normals, uv0, triangles)} or None."""
    out_by = collections.defaultdict(lambda: ([], [], [], []))

    def quad(src, corners, uvs, face):
        P, N, U, T = out_by[src]
        n = len(P)
        P.extend(corners); U.extend(uvs); N.extend([face] * 4)
        for a, b, cc in ((n, n + 1, n + 2), (n, n + 2, n + 3)):
            q = np.cross(P[b] - P[a], P[cc] - P[a])
            T.append((a, b, cc) if q @ face >= 0 else (a, cc, b))
    t = list(tris[k])
    g = np.cross(pos[t[1]] - pos[t[0]], pos[t[2]] - pos[t[0]])
    f = g / max(float(np.linalg.norm(g)), 1e-12)
    if f @ nrm[t].sum(0) < 0:
        f = -f
    edge = next(((a, b) for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0]))
                 if np.linalg.norm((pos[a] - pos[b])[[0, 2]]) < 0.01), None)
    if edge is None:
        return None
    c = pos[edge[0]]
    inner = pos[t].mean(0) - c                                  # along the facade, towards the building's side
    inner[1] = 0.0
    inner -= f * (inner @ f)
    inner /= max(float(np.linalg.norm(inner)), 1e-9)
    base = np.array([c[0], 0.0, c[2]]) + inner * OVERLAY_NUDGE
    for tt in tris:
        tt = list(tt)
        h = np.cross(pos[tt[1]] - pos[tt[0]], pos[tt[2]] - pos[tt[0]])
        if np.linalg.norm(h) < 1e-9 or abs(h @ f) < 0.999 * np.linalg.norm(h):
            continue
        on = [v for v in tt if np.linalg.norm((pos[v] - c)[[0, 2]]) < 0.01]
        if len(on) != 2 or abs(pos[on[0], 1] - pos[on[1], 1]) < 0.05:
            continue
        ys = sorted(float(pos[v, 1]) for v in on)
        room = room_of(pos[tt].mean(0), -f) if room_of is not None else None
        if room is not None:
            ri, rp, ruv, rall = room              # room mesh, its triangle (corners, uv), all its positions
            A = np.c_[(rp - c) @ inner, rp[:, 1], np.ones(3)]
            try:
                coef = np.linalg.solve(A, ruv)
            except np.linalg.LinAlgError:
                room = None
        if room is None:
            # the triangle's uv as an affine function of (distance from the corner along the facade, height)
            A = np.c_[(pos[tt] - c) @ inner, pos[tt, 1], np.ones(3)]
            try:
                coef = np.linalg.solve(A, uv0[tt])
            except np.linalg.LinAlgError:
                continue
            quad(None, [base + [0, y, 0] + f * s for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], -END_WALL_DEPTH),
                                                              (ys[0], -END_WALL_DEPTH))],
                 [np.array([s, y, 1.0]) @ coef for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], -END_WALL_DEPTH),
                                                            (ys[0], -END_WALL_DEPTH))], inner)
            continue
        nr = np.cross(rp[1] - rp[0], rp[2] - rp[0])
        nr /= max(float(np.linalg.norm(nr)), 1e-12)
        if abs(f @ nr) < 0.3:
            continue
        dr = float(((c - rp[0]) @ nr) / (f @ nr))  # where the corner line meets the room's plane, behind the facade
        if dr <= 0.02 or dr > BACKING_NEAR:
            continue
        # the end wall from the facade to the room's plane: the room's texture unfolded past the corner
        quad(ri, [base + [0, y, 0] + f * s for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], -dr), (ys[0], -dr))],
             [np.array([-(dr + s), y, 1.0]) @ coef for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], -dr), (ys[0], -dr))],
             inner)
        # the room's plane carried on from its own end to the corner line, OVERLAY_NUDGE behind it
        near = rall[(np.abs((rall - rp[0]) @ nr) < 0.02) & (rall[:, 1] > ys[0] - 0.1) & (rall[:, 1] < ys[1] + 0.1)]
        s_min = float(((near - c) @ inner).min()) if len(near) else 0.0
        if s_min > 0.01:
            def on_room(y, s):
                q = np.array([c[0], y, c[2]]) + inner * s
                return q - f * (((q - rp[0]) @ nr) / (f @ nr) + OVERLAY_NUDGE)
            quad(ri, [on_room(y, s) for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], s_min), (ys[0], s_min))],
                 [np.array([s, y, 1.0]) @ coef for y, s in ((ys[0], 0.0), (ys[1], 0.0), (ys[1], s_min), (ys[0], s_min))],
                 f)
    if not out_by:
        return None
    return {k_: (np.array(P), np.array(N), np.array(U), T) for k_, (P, N, U, T) in out_by.items()}
BACKING_ROOM_BEHIND = 0.1
# open shells whose window backings face out only (building_key): seen from behind s7_l3's open back, its two-sided
# backings stood in front of the facade's inner side and the whole tower read as flat dark faces (out32)
BACKING_OUT_ONLY = {"s7l3"}
# landmark towers (building_key) whose pieces go in objects of their own, not merged with other buildings over a tile,
# and are listed whole (build_pvs): `s7_l3` came in only through tile objects of other buildings, so from the start
# straight its crown stood alone over the HKS gantry (F10 41721, photo 28) and from far off its window backings showed
# as flat dark slabs without the facade (photo-mode F10 41071). Tried with {"s7l3"} (out31 / out32: 7 objects
# in 62 of 74 sections, max 663 a section, streaming mean 52.4 MB, audits clean): the whole tower then showed, but
# seen from behind its open shell the two-sided window backings, in front of the facade's inner side, are flat dark
# faces over the whole tower; its backings now face out only (BACKING_OUT_ONLY). Listed exactly
# where FM1's own lists hold one of its meshes (out35 listed it by its size's reach too, 62 of 74 sections).
LANDMARK_WHOLE = {"s7l3"}
# the outer walls beyond the tunnel's walls and its open side's low panels (scene_groups): distance and height (above
# the roof, under the back straight that crosses the tunnel)
TUNNEL_SHELL_TEX, TUNNEL_SHELL, TUNNEL_SHELL_H = r"tunnel_(wall|lower)", 6.0, 6.0
# The tunnel's light (cfg "tunnel_light"). FM4's cars take their light from the road's lightmap seen from
# above (overhead_pieces) and its probes (TUNNEL_PROBE), the shell's own light from a dim diffuse and a pool round each lamp.
TUNNEL_TEX = r"tunnel_(wall\d?|top2?|lower|outerwall|entpanel)$"
TUNNEL_LAMP_TEX = r"s9_tunnel_lights"
TUNNEL_DIM = 0.15                       # the shell's diffuse, linear: 15 % as the base, pools to about 35 %
TUNNEL_LIGHT = ("tunnellight",)         # the shell's lightmap: a ramp, base to pool (tunnel_light_image)
TUNNEL_LIGHT_LEVELS, TUNNEL_LIGHT_H = 64, 64
TUNNEL_BASE, TUNNEL_PEAK = (0.12, 0.105, 0.12), (0.33, 0.25, 0.16)      # lerp(DarkColor, LightColor, lightmap) wanted, warm at the pool
TUNNEL_EDGE, TUNNEL_POOL = 3.5, 3.5     # the shell cut to this edge length (m) so a vertex carries the pool; the pool's radius
TUNNEL_CENTRE_STEP, TUNNEL_CENTRE_SIZE = 12.0, (1.6, 0.5, 0.12)         # the centre lamps: spacing along the line; length, width, depth
TUNNEL_CENTRE_GAP = 10.2                                                # m between the wall lamps across the tunnel (9.7-10): wider is a side bay
# FM4's reflection cube leaves out an object whose box centre is about 150 m or more from the car (F10 29905: 148.5 drawn, 151.9 not), so a
# roof object as long as a tile dropped out of the reflection over part of its own length: the shell and its lamps go in squares this size
TUNNEL_CELL = 100.0
TUNNEL_LAMP_NAME = r"tunnellight|tunnel_centre_lamp"
# cfg "road_shadows": the flat meshes on the "road" template, which receives the cars' sun shadows (FM1's on diff_1 do not, F10 18951)
ROAD_SHADOW_MESH = r"(road|curbing|terrain)_?\d"
_ROAD_MESH = ROAD_SHADOW_MESH        # cfg "road_shadow_mesh" (a track's own road mesh names; set by build_scene)
_ROAD_FAR_OWN = False                # cfg "road_far_own_vertices" (road_parts; set by build_scene)
# m: how high a roof or bridge counts; the cells' longest edge; the first, coarse cut; how far from the line (road_parts); halvings to find the sun's edge on a cell's edge (cut_along)
ROAD_COVER_H, ROAD_CELL, ROAD_COARSE, ROAD_NEAR, ROAD_EDGE_STEPS = 25.0, 1.5, 6.0, 24.0, 5
# cfg "road_sun_lift": the "road" template's light is min(albedo colour lerp(Dark, Light, lightmap), albedo colour
# (Dark + (Light - Dark) lerp(ShadowColor, 1, shadow))) per channel [V: PS 9183F2DD's microcode; colour = the vertex colour]. On a dim street
# lightmap a car's shadow only shows under a ShadowColor below the lightmap (Tokyo's was 0: a blue-black shadow whose soft edge is all but
# lost). So the sunlit cells read a copy of their lightmap lifted per channel, lm' = a + g lm (a = Dark (g - 1) / (Light - Dark): the lerp
# x g), with a vertex colour of 1 / g: they light as before, texel for texel, while the shadow caps them at albedo (Dark + (Light - Dark)
# ShadowColor) / g, as FM4's own roads with a lightmap near 1 and a stock ShadowColor. g is local (road_lift_pages): one gain for the lap
# left the darker half of the sunlit street under ShadowColor (no shadow) or clipped the brightest. Off unless a track's cfg asks
# (not)
_ROAD_LIFT = None                    # {"dark", "light"[, "radius", "top", "sun"]} (build_scene) or None
ROAD_LIFT_RADIUS = 10.0              # m: the reference level's reach (road_lift_pages)
# the lifted lightmap's level at the reference, per channel. Green stays under the road's highlight gate: the road effects light their
# highlight by sat((lightmap green - TrackLightMapParams.z) / (w - z)), c224 = (17, 17, 0.657, 1) on Tokyo [V: PS 9183F2DD and 49E64409's
# microcode; F10 35209 with green lifted to 0.8 drew a sun glare on the road that today's dusk lightmap never opens]
ROAD_LIFT_TOP = (1.0, 0.64, 1.0)
# the lifted templates' diffuse factor (template_ps): their vertex colour is 1 / the lift over this, so it can pass 1 for the sun's
# brightening (cfg "sun", road_sun_gain)
ROAD_LIFT_GAIN = 2.0


def lift_gain():
    """ROAD_LIFT_GAIN when cfg "sun" brightens the sunlit street (a colour over 1), else 1 (the colours' full 8 bits for the lift)."""
    return ROAD_LIFT_GAIN if float((_ROAD_LIFT or {}).get("sun", 1.0)) > 1.0 else 1.0
ROAD_SUN_BAND = 0.15                 # the sun map's 0..1 over which the brightening comes in from the cut (about 1 m; road_sun_gain)
# cfg "road_shade_fade": h, the half-width in the sun map's 0..1 of the band across the old cut (0.5) where a car's shadow fades
# out into a building's shade (_road_parts_fade; the map is averaged over about 6 m, 0.15 is about 1 m: 0.3 a band of about 3.6 m). None:
# the hard cut, as every track built before
_ROAD_FADE = None
ROAD_FADE = ("roadfade",)           # the band's lightmap key (road_fade_image)
ROAD_FADE_TEXELS = 256
# cfg "road_bake" (off unless a cfg names it): the buildings' sun shade baked into the street's light, FM4's way (Suzuka's road
# lightmaps: sun bright, shade at about ShadowColor's level, soft): {"from", "to"} m of the lap whose street (within ROAD_NEAR of those
# line points, not under a roof or deck: tunnels and bridges keep their light) is baked, "texel" m, "blur" m (the edge's softness), "sun"
# (the sunlit level in lerp units per channel) and "colour" (the vertex colour per channel: the street's brightness). Every street and
# paint triangle there takes the cars' shadows, uncut, on a baked page per tile (road_bake_pieces); a car's shadow merges into the baked
# shade, so no cut and no band. FM1's night-baked lamp pools are not carried into the day (the decision).
# "tunnel_ramp" (m): the street under a roof or deck baked too, on pages of its own, its light going over that depth from the
# shade outside into the roof's own of today, so a tunnel's mouth has no line (road_bake_pieces)
_ROAD_BAKE = None
ROAD_BAKE_DEFAULTS = {"texel": 0.5, "blur": 0.75, "sun": (0.61, 0.40, 0.68), "colour": (0.32, 0.49, 0.37)}
ROAD_BAKE_MAX_SIDE = 1024           # a page's side at most (a larger box takes texels twice the size)
ROAD_BAKE_ALIGN = 32                # texels: the pages' corners on this lattice
ROAD_BAKE_ROOF_DZ = 2.0             # m: cfg "tunnel_ramp", how far above or below a roof's floor the open street counts as its mouth
ROAD_BAKE_ROOF_GAP = 2.0            # m: and how far into the open its mouth starts (a slot in a roof, open straight up, is no mouth)
# cfg "cube_min": the pass slots that draw an object into the car's reflection cube (pass 1); m: an object this near a
# tunnel lamp and no higher stays in it. The rear-view mirror draws pass 2, slots of its own; FM4's own tracks
# have many objects with pass 2 and no pass 1 (Le Mans 580). cfg "mirror_pass" keeps pass 2 on the objects left out of the cube
CUBE_SLOTS, MIRROR_SLOTS, CUBE_TUNNEL = (3, 4, 5), (6, 7, 8), 70.0
# cfg "street_lamps", the lit lens's gain: FM1 marks a lamp's lit faces class 18; of those the lenses, by their boxes (u0, v0, u1, v1) in the lamp's
# texture, not the poles and boxes also in that class, go on a white lightmap: texel x gain x LightColor, FM4's warm dusk colour
LAMP_LIGHT = ("lamplight",)
LAMP_LENS = ((r"streetlight_0[123]$", ((0.0, 0.0, 0.5, 0.28), (0.0, 0.55, 0.25, 0.9), (0.5, 0.57, 1.0, 0.7))), (r"lightpole_curved01$", ((0.0, 0.5, 0.5, 0.9),)))
# what Bernese Alps' tunnels hold [V: Alps_ribbon00-02, darkest 3 %: DC 0.013-0.075, the second term about -1 x DC: light from above],
# warm as these lamps
TUNNEL_PROBE = (0.03, -0.03, 0.0, 0.0, 0.026, -0.03, 0.0, 0.0, 0.02, -0.03, 0.0, 0.0)
OVERHEAD_HALF, OVERHEAD_STEP, OVERHEAD_RAMP = 8.0, 40.0, 10.0           # half width, object length, fade at the ends (m)
OVERHEAD_LEVEL = 0.2                    # its lightmap under the roof; the car's light barely moves below about 0.9 [V: tunnel_test3]
OVERHEAD_LIGHT = ("overheadlight",)
BACKING_RGB = (34, 38, 48)
BACKING_KEY = ("solid",) + BACKING_RGB
NO_DIFFUSE_KEY = ("solid", 110, 110, 110)
# the lit rooms behind FM1's windows (scene_groups): their flat lightmap's name and the constant they get instead
INTERIOR_LM_TEX, INTERIOR_LM = "white_interior", 0.7
INTERIOR_LM_KEY = ("solid",) + (round(INTERIOR_LM * 255),) * 3


def layer_priority(m):
    cls = m.material & 0xFF
    if re.search(r"int(win|erior)?(\d|_|$)", m.name.lower()) and cls in (1, 6):
        return 0
    return {14: 2, 15: 3, 11: 4}.get(cls, 1)


def overlay_nudges(arc, meshes):
    """({mesh index: offset vector}, [(top, base, gap, why) left exact]): FM1's overlapping coplanar pairs whose surfaces
    lie closer than OVERLAY_GAP where they overlap (a triangle centre of one over the other within OVERLAY_TOUCH, the
    median distance). The one FM1 draws on top (layer_priority: alpha / glow / line over base; within a class FM1's
    later mesh) moves OVERLAY_NUDGE along its face normal there, every vertex by the same vector, a nudged base's own
    offset added; only if it shares no vertex (1 mm) with another mesh, which would open that join."""
    tri, nrm_of, keys = {}, {}, {}
    planes = collections.defaultdict(list)
    owners = collections.defaultdict(set)
    for m in meshes:
        if m.length not in (24, 28) or skip_reason(arc, m):
            continue
        try:
            pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        except ValueError:
            continue
        if not tris:
            continue
        for k in set(map(tuple, np.round(pos * 1000).astype(np.int64))):
            owners[k].add(m.index)
        keys[m.index] = pos
        T = np.array(tris)
        a, b, c = pos[T[:, 0]], pos[T[:, 1]], pos[T[:, 2]]
        n = np.cross(b - a, c - a)
        ar = np.linalg.norm(n, axis=1)
        ok = ar > 1e-8
        # each triangle's front: the side its vertex normals point to
        fn = n / np.maximum(ar, 1e-12)[:, None]
        fn *= np.where((fn * (nrm[T[:, 0]] + nrm[T[:, 1]] + nrm[T[:, 2]])).sum(1) < 0, -1.0, 1.0)[:, None]
        tri[m.index] = (a, b, c)
        nrm_of[m.index] = fn
        big = ar > 0.1
        ctr = (a + b + c) / 3
        d = (fn * ctr).sum(1)
        for key, cc in zip(zip(map(tuple, np.round(fn[big & ok] * 20).astype(int)),
                               np.round(d[big & ok] * 20).astype(int)), ctr[big & ok]):
            planes[key].append((m.index, cc))
    cand = set()
    for (nk, dk), lst in planes.items():
        here = collections.defaultdict(list)
        for i, cc in lst:
            here[i].append(cc)
        for dd in (0, 1):                  # this plane bin and the next (a pair 1 mm apart may straddle a bin edge)
            there = collections.defaultdict(list)
            for i, cc in planes.get((nk, dk + dd), ()):
                there[i].append(cc)
            for i in here:
                for j in there:
                    if i < j or (dd and i != j):
                        x, y = min(i, j), max(i, j)
                        if (x, y) in cand:
                            continue
                        A_, B_ = np.array(here[i]), np.array(there[j])
                        if np.min(np.linalg.norm(A_[:, None, :] - B_[None, :, :], axis=2)) < 1.5:
                            cand.add((x, y))
    M = {m.index: m for m in meshes}
    pri = {m.index: (layer_priority(m), m.index) for m in meshes}
    close = []
    for i, j in sorted(cand):
        top, base = (j, i) if pri[j] > pri[i] else (i, j)
        a, b, c = tri[top]
        P = (a + b + c) / 3
        a2, b2, c2 = tri[base]
        near = np.linalg.norm(P[:, None] - ((a2 + b2 + c2) / 3)[None], axis=2).min(1) < 4
        if not near.any():
            continue
        idx = np.nonzero(near)[0][:200]
        dist = _point_tri_dist(P[idx], a2, b2, c2)
        on = np.isfinite(dist) & (dist < OVERLAY_TOUCH)
        if not on.any():
            continue
        gap = float(np.median(dist[on]))
        if gap < OVERLAY_GAP and nrm_of[top][idx[on]].mean(0) @ nrm_of[base].mean(0) > -0.5:
            close.append((top, base, gap, nrm_of[top][idx[on]].mean(0)))
    nudges, left = {}, []
    pairs = {}
    # bases first, so a nudged base's offset is known to the overlays on it
    for top, base, gap, n in sorted(close, key=lambda x: pri[x[0]]):
        others = set()
        for k in map(tuple, np.round(keys[top] * 1000).astype(np.int64)):
            others |= owners[k]
        others.discard(top)
        if others:
            if gap < OVERLAY_EXACT and (M[top].name, M[base].name) in OVERLAY_FIGHTS:
                # only the triangles that lie on the base move, on vertices of their own (layer_fixes applies them)
                a, b, c = tri[top]
                P = (a + b + c) / 3
                a2, b2, c2 = tri[base]
                C2 = (a2 + b2 + c2) / 3
                mv = {}
                for s in range(0, len(P), 256):
                    near = np.linalg.norm(P[s:s + 256, None] - C2[None], axis=2).min(1) < 4
                    idx = s + np.nonzero(near)[0]
                    if not len(idx):
                        continue
                    dist = _point_tri_dist(P[idx], a2, b2, c2)
                    for k in idx[np.isfinite(dist) & (dist < OVERLAY_GAP)]:
                        mv[int(k)] = nudges.get(base, np.zeros(3)) + nrm_of[top][k] * OVERLAY_NUDGE
                pairs[top] = mv
            left.append((top, base, gap, f"shares vertices with {len(others)} other mesh(es)"))
            continue
        n = n / max(float(np.linalg.norm(n)), 1e-9)
        v = nudges.get(base, np.zeros(3)) + n * OVERLAY_NUDGE
        if top not in nudges or np.linalg.norm(v) > np.linalg.norm(nudges[top]):
            nudges[top] = v
    overlay_nudges.tri_moves = pairs
    return nudges, [(M[t].name, M[b].name, g, w) for t, b, g, w in left], len(close)


def layer_fixes(arc, meshes):
    """(whole-mesh nudges {mesh: vector}, per-triangle moves {mesh: {triangle: vector}}, left-out triangles {mesh:
    set} (none), stats): overlay_nudges, with the per-triangle moves of the OVERLAY_FIGHTS pairs and of the
    BACK_TO_BACK_FIGHTS copies. Nothing else changes."""
    nudges, left, n_close = overlay_nudges(arc, meshes)
    moves = dict(overlay_nudges.tri_moves)
    for mi, mv in back_to_back_moves(arc, meshes).items():
        moves.setdefault(mi, {}).update(mv)
    return nudges, moves, {}, (left, n_close, {"triangles moved": {k: len(v) for k, v in moves.items()}})


def back_to_back_moves(arc, meshes):
    """{mesh index: {triangle: vector}}: the back-to-back copies in BACK_TO_BACK_FIGHTS meshes (alpha-tested; the same
    three corners within 1 mm, fronts opposite), each moved OVERLAY_NUDGE / 2 along its own front."""
    at = collections.defaultdict(list)
    for m in meshes:
        if m.name not in BACK_TO_BACK_FIGHTS or m.length not in (24, 28) or skip_reason(arc, m):
            continue
        if not (m.alpha_test or (m.material & 0xFF) in (11, 1)):
            continue
        try:
            pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        except ValueError:
            continue
        if not tris:
            continue
        T = np.array(tris)
        a, b, c = pos[T[:, 0]], pos[T[:, 1]], pos[T[:, 2]]
        n = np.cross(b - a, c - a)
        ar = np.linalg.norm(n, axis=1)
        fn = n / np.maximum(ar, 1e-12)[:, None]
        fn *= np.where((fn * (nrm[T[:, 0]] + nrm[T[:, 1]] + nrm[T[:, 2]])).sum(1) < 0, -1.0, 1.0)[:, None]
        K = np.round(pos * 1000).astype(np.int64)
        for k, t in enumerate(T):
            if ar[k] > 1e-8:
                at[tuple(sorted(map(tuple, K[t])))].append((m.index, k, fn[k]))
    moves = collections.defaultdict(dict)
    for L in at.values():
        for i in range(len(L)):
            for j in range(i + 1, len(L)):
                if L[i][2] @ L[j][2] < -0.99:
                    for mi, k, f in (L[i], L[j]):
                        moves[mi][k] = f * (OVERLAY_NUDGE / 2)
    return dict(moves)


def apply_tri_fixes(pos, nrm, uv0, lm, tris, moves, drops):
    """The mesh arrays with `drops` (triangle numbers) left out and each triangle in `moves` on three vertices of its own
    moved by its vector (its neighbours keep FM1's)."""
    out = []
    P, N, U, L = [pos], [nrm], [uv0], [lm] if lm is not None else None
    n = len(pos)
    for k, t in enumerate(tris):
        if k in drops:
            continue
        v = moves.get(k)
        if v is None:
            out.append(tuple(t))
            continue
        t = list(t)
        P.append(pos[t] + v); N.append(nrm[t]); U.append(uv0[t])
        if L is not None:
            L.append(lm[t])
        out.append((n, n + 1, n + 2))
        n += 3
    return (np.concatenate(P), np.concatenate(N), np.concatenate(U),
            np.concatenate(L) if L is not None else None, out)


def _track_native():
    """The track importers' C (scripts\\data\\track_native.py, setup\\native\\fm4track.c), or None: the Python here then."""
    try:
        import track_native
    except ImportError:
        return None
    return track_native if track_native.lib() is not None else None


def _ray_first(o, dv, v0, e1, e2, tmin=0.3):
    """Distance along each ray (rows of o, one direction dv) to its first triangle hit (beyond tmin m), inf if none:
    (rays,) for (rays, 3) origins and (tris, 3) triangle arrays. In C when the library is there (the same values)."""
    nat = _track_native()
    if nat is not None:
        t = nat.ray_first(o, dv, v0, e1, e2, tmin)
        if t is not None:
            if nat.CHECK:
                nat.check("ray_first", t, _ray_first_py(o, dv, v0, e1, e2, tmin))
            return t
    return _ray_first_py(o, dv, v0, e1, e2, tmin)


def _ray_first_py(o, dv, v0, e1, e2, tmin=0.3):
    """_ray_first in numpy (the reference of the C)."""
    h = np.cross(dv, e2)
    a = (e1 * h).sum(1)
    ok = np.abs(a) > 1e-9
    f = np.where(ok, 1.0 / np.where(ok, a, 1.0), 0.0)
    s = o[:, None, :] - v0[None]
    u = f * (s * h).sum(2)
    q = np.cross(s, e1[None])
    v = f * (q * dv).sum(2)
    t = f * (e2[None] * q).sum(2)
    hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > tmin)
    return np.where(hit, t, np.inf).min(1) if hit.shape[1] else np.full(len(o), np.inf)


def _ray_hit(o, dv, v0, e1, e2, tmin=0.3):
    """(distance, triangle) of each ray's first hit as _ray_first; triangle -1 where none."""
    nat = _track_native()
    if nat is not None:
        r = nat.ray_first(o, dv, v0, e1, e2, tmin, index=True)
        if r is not None:
            if nat.CHECK:
                nat.check("ray_hit", r, _ray_hit_py(o, dv, v0, e1, e2, tmin))
            return r
    return _ray_hit_py(o, dv, v0, e1, e2, tmin)


def _ray_hit_py(o, dv, v0, e1, e2, tmin=0.3):
    """_ray_hit in numpy (the reference of the C)."""
    if not len(v0):
        return np.full(len(o), np.inf), np.full(len(o), -1)
    h = np.cross(dv, e2)
    a = (e1 * h).sum(1)
    ok = np.abs(a) > 1e-9
    f = np.where(ok, 1.0 / np.where(ok, a, 1.0), 0.0)
    s = o[:, None, :] - v0[None]
    u = f * (s * h).sum(2)
    q = np.cross(s, e1[None])
    v = f * (q * dv).sum(2)
    t = f * (e2[None] * q).sum(2)
    t = np.where(ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > tmin), t, np.inf)
    j = t.argmin(1)
    d = t[np.arange(len(o)), j]
    return d, np.where(np.isfinite(d), j, -1)


def scene_triangles(arc, meshes):
    """Every drawn FM1 surface's triangles in FM4's frame, for ray tests: {'idx' (mesh index per triangle), 'opq'
    (not alpha-tested), 'V0', 'E1', 'E2' (corner and edges), 'N' (front normal), 'lo' / 'hi' (boxes), 'cand' (the
    alpha-cut facades backing_depths looks at: (mesh index, positions, normals, triangles)), 'meta' ({mesh index:
    (class, diffuse name)})}."""
    allp = []
    cand = []
    meta = {}
    for m in meshes:
        if m.length not in (24, 28) or skip_reason(arc, m):
            continue
        try:
            pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        except ValueError:
            continue
        if not tris:
            continue
        meta[m.index] = (m.material & 0xFF, arc.entries[m.diffuse]["name"] if m.diffuse is not None else "")
        T = np.array(tris)
        a, b, c = pos[T[:, 0]], pos[T[:, 1]], pos[T[:, 2]]
        n = np.cross(b - a, c - a)
        # FM1's winding against its normals: the side the vertex normals point to is the front
        flip = np.sign((n * (nrm[T[:, 0]] + nrm[T[:, 1]] + nrm[T[:, 2]])).sum(1, keepdims=True))
        cls = m.material & 0xFF
        # FM1's glass facades (class 14) without the alpha-test bit show their windows' transparency in FM4 too
        # (s4_rx1_bldg's windows showed the sky): see-through like the alpha-tested ones
        glass = cls == 14 and not m.alpha_test
        alpha = None
        if (m.alpha_test or glass) and m.diffuse is not None:
            try:
                fmt, w, h, lv = texture_chain(arc.data(m.diffuse))
                alpha = decode_dxt_np(lv[0], w, h, fmt)[..., 3]
            except Exception:
                alpha = None
        see_through = m.alpha_test or (glass and alpha is not None and bool((alpha < 128).any()))
        allp.append((m.index, not see_through, a, b - a, c - a, n * np.where(flip == 0, 1, flip)))
        if see_through and (cls == 14 or cls == 6 and re.search(BACKING_BUILDING, m.name.lower())) and not re.search(
                BACKING_SKIP, (m.name + " " + meta[m.index][1].split("__")[-1]).lower()):
            cand.append((m.index, pos, nrm, T, uv0, alpha))
    S = {"idx": np.concatenate([np.full(len(x[2]), x[0]) for x in allp]),
         "opq": np.concatenate([np.full(len(x[2]), x[1]) for x in allp]), "cand": cand, "meta": meta,
         "names": {m.index: m.name for m in meshes}}
    S["V0"], S["E1"], S["E2"], S["N"] = (np.concatenate([x[k] for x in allp]) for k in (2, 3, 4, 5))
    S["lo"] = np.minimum(S["V0"], np.minimum(S["V0"] + S["E1"], S["V0"] + S["E2"]))
    S["hi"] = np.maximum(S["V0"], np.maximum(S["V0"] + S["E1"], S["V0"] + S["E2"]))
    return S


def _uv_holes(alpha, uv):
    """Whether a triangle's texels (uv: its three corners) hold a hole (alpha < 128), sampled about one texel apart
    (up to 256 steps a side): the 15-point test of backing_depths misses the few windows of a big triangle."""
    h_, w_ = alpha.shape
    px = uv * [w_, h_]
    n = int(min(max(np.linalg.norm(px[[1, 2, 0]] - px, axis=1).max(), 4), 256))
    i, j = np.mgrid[0:n + 1, 0:n + 1]
    keep = i + j <= n
    u, v = i[keep] / n, j[keep] / n
    p = (1 - u - v)[:, None] * uv[0] + u[:, None] * uv[1] + v[:, None] * uv[2]
    return bool((alpha[(np.mod(p[:, 1], 1.0) * h_).astype(int) % h_, (np.mod(p[:, 0], 1.0) * w_).astype(int) % w_] < 128).any())


def face_backing(pos, nrm, tris, depth):
    """A backing for FM1's triangles `tris`, each corner moved `depth` behind along its own face's normal (no mitre),
    corners shared between triangles of one face plane (a vertex per FM1 position and face normal): (positions,
    normals, triangles facing out). At a convex corner the mitred backing ended `depth` short of the corner on each
    face, and a ray through a face's last window texels passed beside it (BACKING_CORNERS)."""
    P, Nn, out, key = [], [], [], {}
    for a, b, c in tris:
        g = np.cross(pos[b] - pos[a], pos[c] - pos[a])
        g /= max(float(np.linalg.norm(g)), 1e-12)
        f = g if g @ (nrm[a] + nrm[b] + nrm[c]) >= 0 else -g
        ids = []
        for v in (a, b, c):
            kk = (int(v), tuple(np.round(f, 3)))
            if kk not in key:
                key[kk] = len(P)
                P.append(pos[v] - f * depth)
                Nn.append(f)
            ids.append(key[kk])
        out.append(tuple(ids) if g @ f >= 0 else (ids[0], ids[2], ids[1]))
    return np.array(P), np.array(Nn), out


def backing_depths(S):
    """{mesh index: ([triangle numbers], per-vertex offset (n, 3))}: the upright triangles of FM1's alpha-cut facades
    (class 14) that show nothing behind their windows, and where their backing goes (the vertex minus its offset). A
    ray from a triangle inward that meets no opaque surface facing it within BACKING_NEAR would show the sky or the
    street beyond: that triangle gets a flush dark backing BACKING_FLUSH behind it. Sloped and flat triangles (glass
    roofs, pyramids) and lettering, boards, scaffolds and fences (BACKING_SKIP) get none. `S`: scene_triangles."""
    idx, opq, V0, E1, E2, N, lo, hi = (S[k] for k in ("idx", "opq", "V0", "E1", "E2", "N", "lo", "hi"))
    out = {}
    backing_depths.dense = []
    backing_depths.deep = {}
    # barycentric sample points over a triangle (its texels: is there a window, a hole, to back at all?)
    bw = np.array([(i / 4, j / 4, 1 - i / 4 - j / 4) for i in range(5) for j in range(5 - i)])
    for mi, pos, nrm, T, uv0, alpha in S["cand"]:
        a, b, c = pos[T[:, 0]], pos[T[:, 1]], pos[T[:, 2]]
        if alpha is not None:
            h_, w_ = alpha.shape
            uvs = np.einsum("sk,tkd->tsd", bw, uv0[T])          # (tris, samples, 2)
            px = (np.mod(uvs[..., 0], 1.0) * w_).astype(int) % w_
            py = (np.mod(uvs[..., 1], 1.0) * h_).astype(int) % h_
            holes = (alpha[py, px] < 128).any(1)
        else:
            holes = np.ones(len(T), bool)
        area = np.linalg.norm(np.cross(b - a, c - a), axis=1) / 2
        ctr = (a + b + c) / 3
        dn = nrm[T[:, 0]] + nrm[T[:, 1]] + nrm[T[:, 2]]
        dn /= np.maximum(np.linalg.norm(dn, axis=1, keepdims=True), 1e-9)
        bl, bh = pos.min(0) - BACKING_REACH, pos.max(0) + BACKING_REACH
        near = np.all((hi >= bl) & (lo <= bh), axis=1) & (idx != mi)
        v0, e1, e2, nn, op = V0[near], E1[near], E2[near], N[near], opq[near]
        seen = np.zeros(len(ctr), bool)

        def open_behind(k):
            dv = -dn[k]
            facing = op & ((nn * dv).sum(1) < 0)
            # from 1 cm on: a room or window picture a few cm to 0.3 m behind the glass counts (with the old 0.3 m start
            # it was missed and the flush backing, 2.5 cm in, hid it: 4,339 audit rays, the lit rooms at 31581 / the
            # subway corner gone dark, in an audit)
            t_opq = _ray_first(ctr[k:k + 1], dv, v0[facing], e1[facing], e2[facing], tmin=BACKING_ROOM_MIN)[0]
            room[k] = t_opq
            # nothing opaque facing it close behind (an interior, a back wall): a surface further off (the next building)
            # hides the sky from straight on only, and the windows showed it from the side (F10 31581 / 11643)
            return t_opq > BACKING_NEAR
        room = np.full(len(ctr), np.inf)
        # in C when the library is there (the same values); the Python loop below is its reference
        nat = _track_native()
        fast = None
        if nat is not None:
            todo = ~((np.abs(dn[:, 1]) > 0.3) | (area < 1e-4) | ~np.asarray(holes, bool))
            fast = nat.open_behind(ctr, dn, todo, nn, op, v0, e1, e2, BACKING_ROOM_MIN, BACKING_NEAR)
        if fast is None or nat.CHECK:
            for k in range(len(ctr)):
                if abs(dn[k, 1]) > 0.3 or area[k] < 1e-4 or not holes[k]:
                    continue                # flat, tiny, or no window in it (a solid panel: `s7_l3`'s roof signs)
                seen[k] = open_behind(k)
            if fast is not None:
                nat.check("open_behind", fast, (room, seen))
        else:
            room, seen = fast
        corners = S.get("names", {}).get(mi) in BACKING_CORNERS and alpha is not None
        # BACKING_DENSE: from each listed triangle over the coplanar triangles joined to it by an edge
        # (up to the backed ones), those with a window texel (texel by texel) and nothing close behind
        # are backed too; in the shared, mitred backing, so they meet their neighbours' backing edge
        # to edge (on vertices of its own the annex's backing left a hairline along the diagonal)
        seeds = list(BACKING_DENSE.get((S.get("names", {}).get(mi), mi), ())) if alpha is not None else []
        if seeds or corners:
            K = np.round(pos * 1000).astype(np.int64)
            gn = np.cross(b - a, c - a)
            gn /= np.maximum(np.linalg.norm(gn, axis=1, keepdims=True), 1e-12)
            edges = collections.defaultdict(list)
            for k, t in enumerate(T):
                for p0, p1 in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
                    edges[tuple(sorted((tuple(K[p0]), tuple(K[p1]))))].append(k)
            if corners:
                # BACKING_CORNERS: an unbacked triangle round a corner from a backed one (an edge shared at an angle): a
                # ray through the backed face's last window texels passed the backing's mitred end into the open shell
                # beside it (thin light slits down s7_l3's corner)
                for ks in edges.values():
                    for i_ in ks:
                        for j_ in ks:
                            if seen[i_] and not seen[j_] and abs(gn[i_] @ gn[j_]) < 0.9:
                                seeds.append(j_)
            todo, done = list(seeds), set()
            while todo and len(done) < BACKING_DENSE_MAX + len(seeds):
                k = todo.pop()
                if k in done or seen[k]:
                    continue
                done.add(k)
                if abs(dn[k, 1]) > 0.3 or area[k] < 1e-4 or not _uv_holes(alpha, uv0[T[k]]) or not open_behind(k):
                    continue
                seen[k] = True
                backing_depths.dense.append((mi, int(k)))
                t = T[k]
                for p0, p1 in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
                    todo += [j for j in edges[tuple(sorted((tuple(K[p0]), tuple(K[p1]))))]
                             if j != k and abs(gn[j] @ gn[k]) > 0.999]
        # (tried, not kept: deciding a window quad's two triangles together by a test at the quad's centre
        # backed 409 more quads and hid more of FM1's rooms at the subway corner and 31581, photos 31 / 32)
        if seen.any():
            out[mi] = [int(k) for k in np.nonzero(seen)[0]]
        if corners:
            # BACKING_CORNERS: windows with a room close behind keep it, and a second backing goes in BEHIND the rooms
            # (the deepest room's distance + BACKING_ROOM_BEHIND): where a room ends short of the facade's corner, the
            # sky showed beside it (the subway-corner building's left edge)
            rk = [int(k) for k in np.nonzero(~seen & np.isfinite(room) & (room <= BACKING_NEAR))[0]]
            if rk:
                backing_depths.deep[mi] = (rk, min(float(room[rk].max()) + BACKING_ROOM_BEHIND, BACKING_NEAR))
    # flush: BACKING_FLUSH behind the facade, each FM1 position moved by the mitred offset of the facade triangles
    # meeting there (o . n = depth for each of their outward normals), so backings meet at corners, also across meshes;
    # 0.5-3 m deep, a 1 m sliver's backing was bypassed by a ray 29 degrees off its normal (review 2.4)
    at = collections.defaultdict(list)
    for mi, pos, nrm, T, uv0, alpha in S["cand"]:
        a, b, c = pos[T[:, 0]], pos[T[:, 1]], pos[T[:, 2]]
        fn = np.cross(b - a, c - a)
        fn /= np.maximum(np.linalg.norm(fn, axis=1, keepdims=True), 1e-12)
        fn *= np.where((fn * (nrm[T[:, 0]] + nrm[T[:, 1]] + nrm[T[:, 2]])).sum(1) < 0, -1.0, 1.0)[:, None]
        for k, t in enumerate(T):
            for v in t:
                at[tuple(np.round(pos[v] * 1000).astype(np.int64))].append(fn[k])
    def mitred(pos, nrm, T, ks, depth):
        off = np.zeros((len(pos), 3))
        for v in set(int(x) for k in ks for x in T[k]):
            nv = nrm[v] / max(float(np.linalg.norm(nrm[v])), 1e-9)
            N_ = np.array([n for n in at[tuple(np.round(pos[v] * 1000).astype(np.int64))] if n @ nv > -0.5])
            o = nv * depth
            if len(N_):
                N_ = np.unique(np.round(N_, 4), axis=0)
                o_, *_ = np.linalg.lstsq(N_, np.full(len(N_), depth), rcond=None)
                if np.linalg.norm(o_) <= 3 * depth:
                    o = o_
            off[v] = o
        return off
    res = {}
    for mi, pos, nrm, T, uv0, alpha in S["cand"]:
        if mi in out:
            res[mi] = (out[mi], mitred(pos, nrm, T, out[mi], BACKING_FLUSH))
        if mi in backing_depths.deep:
            ks, depth = backing_depths.deep[mi]
            backing_depths.deep[mi] = (ks, mitred(pos, nrm, T, ks, depth), depth)
    return res


def tunnel_shell(pos, nrm, uv0, lm, tris, dist, S, mesh_index):
    """The outer wall `dist` metres beyond a tunnel wall or low side panel (scene_groups): its upright triangles moved
    out along their level normal and stretched from their foot to TUNNEL_SHELL_H above
    it, facing the road; none where FM1 already has a wall that high within that distance
    outside, and none where a floor (a road, a kerb) lies under the new wall (between the
    tubes it stood on the other road). `S`: scene_triangles. Returns (positions, normals,
    uv0, lightmap uv or None, triangles) or None. Heights are set per vertex (its
    column's foot, or foot + TUNNEL_SHELL_H), so triangles sharing an edge stay joined."""
    lo_b = pos.min(0) - dist - 1.0
    hi_b = pos.max(0) + np.array([dist + 1.0, TUNNEL_SHELL_H + 1.0, dist + 1.0])
    lo_b[1] -= 2.0
    near = np.all((S["hi"] >= lo_b) & (S["lo"] <= hi_b), axis=1) & (S["idx"] != mesh_index)
    v0, e1, e2 = S["V0"][near], S["E1"][near], S["E2"][near]
    hv = nrm * np.array([1.0, 0.0, 1.0])
    hv /= np.maximum(np.linalg.norm(hv, axis=1, keepdims=True), 1e-6)
    dxz = np.linalg.norm(pos[:, None, [0, 2]] - pos[None, :, [0, 2]], axis=2)
    foot = np.where(dxz < 1.0, pos[None, :, 1], np.inf).min(1)
    out = pos - hv * dist
    out[:, 1] = np.where(pos[:, 1] > foot + 0.2, foot + TUNNEL_SHELL_H, foot)
    keep = []
    for a, b, c in tris:
        n = nrm[[a, b, c]].sum(0)
        h = np.array([n[0], 0.0, n[2]])
        if np.linalg.norm(h) < 0.7 * np.linalg.norm(n) or np.linalg.norm(h) < 1e-6:
            continue                    # floors, tops and slopes: only the upright faces
        h /= np.linalg.norm(h)
        tri = pos[[a, b, c]]
        y0 = foot[[a, b, c]].min()
        if np.ptp(out[[a, b, c], 1]) < 0.2:
            continue
        o = np.c_[np.full(2, tri[:, 0].mean()), y0 + np.array([TUNNEL_SHELL_H / 2, TUNNEL_SHELL_H - 0.5]),
                  np.full(2, tri[:, 2].mean())]
        if np.max(_ray_first(o, -h, v0, e1, e2)) < dist + 0.5:
            continue                    # a wall as high as the shell already stands there
        top = out[[a, b, c]].mean(0)
        top[1] = y0 + TUNNEL_SHELL_H
        foot_pts = np.array([top + h * k for k in (-1.0, 0.0, 1.0, 2.0)])   # under the wall and either side of it
        d = _ray_first(foot_pts, np.array([0.0, -1.0, 0.0]), v0, e1, e2)
        if np.any(d < TUNNEL_SHELL_H + 1.5):
            continue                    # a floor (a road, the other tube's) under the new wall
        keep.append((a, b, c))
    if not keep:
        return None
    return out, hv, uv0, lm, keep


_ANIM_DUP = set()          # second frames of FM1's flip-book signs (anim_duplicates; set by build_scene)
_FAR_STANDS = set()        # FM1 spectator meshes kept as flat far crowds (crowd_split; set by build_scene)
_AI_PTS = None             # the AI line's (x, y, height) (set by build)
_TUNNEL_LAMPS, _TUNNEL_CENTRE = None, None     # cfg "tunnel_light": every lamp's centre; the centre row (set by build_scene)
_ROAD_SHADOWS, _ROAD_COVER = False, None       # cfg "road_shadows"; {"occ", "sun", "pts", "shade"}: road_occluders, road_sun_points (set by build_scene)
_ROAD_LINES = False                             # cfg "road_lines_receive" (scene_groups; set by build_scene)
_CUBE_MIN = 0.0                                # cfg "cube_min" (set by build_scene)
_CUBE_DROP = CUBE_SLOTS + MIRROR_SLOTS         # the slots no_cube empties: cfg "mirror_pass" (set by build_scene)
_STREET_LAMPS = 0.0                            # cfg "street_lamps" (set by build_scene)


def anim_duplicates(meshes):
    """FM1 mesh indices of the animated signs' later frames that repeat the first frame in place: `<name>_anim2` (3 ...)
    whose box matches its `<name>_anim1` within 0.5 m. Pairs at other heights are two parts of one sign and both stay
    (s4_r1's ring band: dropping anim2 left anim1 floating 1.3 m over the roof)."""
    boxes = {}
    for m in meshes:
        if (m.material & 0xFF) == 23 and m.length in (24, 28):
            p = np.array(m.positions())
            if len(p):
                boxes[m.name] = (m.index, p.min(0), p.max(0))
    out = set()
    for name, (i, lo, hi) in boxes.items():
        mm = re.match(r"(.*anim)([2-9])$", name)
        if not mm or mm.group(1) + "1" not in boxes:
            continue
        _, lo1, hi1 = boxes[mm.group(1) + "1"]
        if np.abs(lo - lo1).max() < 0.5 and np.abs(hi - hi1).max() < 0.5:
            out.add(i)
    return out


def lamp_lens_tris(dname, uv0, tris):
    """The triangles of a class 18 mesh on texture `dname` that are a lamp's lens (LAMP_LENS), by their middles in the texture."""
    boxes = next((b for tex, b in LAMP_LENS if re.search(tex, dname)), None)
    if boxes is None:
        return []
    uv = np.mod(np.asarray(uv0)[np.array(tris, int)].mean(1), 1.0)
    keep = np.zeros(len(uv), bool)
    for u0, v0, u1, v1 in boxes:
        keep |= (uv[:, 0] >= u0) & (uv[:, 0] < u1) & (uv[:, 1] >= v0) & (uv[:, 1] < v1)
    return [t for t, k in zip(tris, keep) if k]


_SKIP_MESHES = None                            # cfg "skip_meshes" (set by build_scene)
# (FM1's "name" / "name b" meshes at one place are not detail levels: on the parked vehicles they are the two halves of
# each car, truck and trailer, split by the way their faces point (one set the faces seen from one side, the other the
# rest; no surface of one within 5 cm of the other), and FM1 draws both. A rule that left out the set with fewer
# triangles took half of every vehicle in its families (FM1 track-port notes 10.5); it is gone. The same-name LOD rule of
# scene_groups keeps its coverage test.)
_BAKE = None                                   # a look's lightmap bake: the objects' lightmapped geometry (build_scene)


def skip_reason(arc, m):
    cls = m.material & 0xFF
    dname = arc.entries[m.diffuse]["name"] if m.diffuse is not None else ""
    if any(s in m.name.lower() for s in SKIP_NAMES):
        return "occluders (invisible culling geometry)"
    if _SKIP_MESHES and re.search(_SKIP_MESHES, m.name.lower()):
        return "left out by the track's config (skip_meshes)"
    if cls == 16 or m.name.startswith("skybox"):
        return "FM1's night sky box (the donor's dusk dome instead)"
    # (FM1's `glow` textures (class 15) are not additive layers: opaque facade bands, mean colour 60-80, the only
    # surface of their buildings there; left out by name they were see-through strips and a missing floor, review
    # 2.1. They are drawn like FM1's other class 15 meshes, fully bright.)
    if cls == 7:
        return "flat shadow quads under the generic buildings (blended; not in this pass)"
    if cls == 12:
        return "position-only train-bridge lines"
    if CROWD_FM4 and CROWD_STAND_TEX in dname and m.index not in _FAR_STANDS:
        return "grandstand spectators (FM4's own crowd instead)"
    if cls == 23 and m.index in _ANIM_DUP:
        # a flip-book pair's second frame on the first's plane (`..._anim1` / `_anim2`, anim_duplicates; Tokyo has
        # none: its `_anim2` meshes are parts of their own, ANIM_SIGNS moves all 22)
        return "animated signs' second frames (the first frame only)"
    if m.diffuse is None and cls == 15:
        # FM1's spotlight glares: class 15 with the alpha-test bit and `white_light` in the lightmap slot, no diffuse -
        # additive light sprites FM4's opaque / alpha-tested templates cannot draw
        return "additive light sprites (spotlight glares, no diffuse)"
    return None


LOD_COVER = 0.9


def _point_tri_dist(P, A, B, C):
    """Distance from each point to the nearest triangle (A, B, C arrays) whose plane projection holds it; inf if
    none does. In C when the library is there (the same values)."""
    nat = _track_native()
    if nat is not None:
        out = nat.point_tri_dist(P, A, B, C)
        if out is not None:
            if nat.CHECK:
                nat.check("point_tri_dist", out, _point_tri_dist_py(P, A, B, C))
            return out
    return _point_tri_dist_py(P, A, B, C)


def _point_tri_dist_py(P, A, B, C):
    """_point_tri_dist in numpy (the reference of the C)."""
    out = np.full(len(P), np.inf)
    n = np.cross(B - A, C - A)
    nl = np.linalg.norm(n, axis=1)
    ok = nl > 1e-9
    A, B, C, n, nl = A[ok], B[ok], C[ok], n[ok], nl[ok]
    if not len(A):
        return out
    nn = n / nl[:, None]
    for k, p in enumerate(P):
        d = ((p - A) * nn).sum(1)
        q = p - d[:, None] * nn
        w0 = (np.cross(C - B, q - B) * n).sum(1)
        w1 = (np.cross(A - C, q - C) * n).sum(1)
        w2 = (np.cross(B - A, q - A) * n).sum(1)
        inside = (w0 >= -1e-6) & (w1 >= -1e-6) & (w2 >= -1e-6)
        if inside.any():
            out[k] = np.abs(d[inside]).min()
    return out


def covered_share(drop, keep, tol=0.05, seed=1):
    """Share of mesh `drop`'s area that mesh `keep` covers (sample points within `tol`): a real LOD pair is ~1."""
    try:
        (pa, _, _, _, ta, _), (pb, _, _, _, tb, _) = mesh_arrays(drop), mesh_arrays(keep)
    except ValueError:
        return 0.0
    if not ta or not tb:
        return 0.0
    Ta, Tb = np.array(ta), np.array(tb)
    A, B, C = pa[Ta[:, 0]], pa[Ta[:, 1]], pa[Ta[:, 2]]
    area = np.linalg.norm(np.cross(B - A, C - A), axis=1) / 2
    r = np.random.default_rng(seed).random((len(A), 2))
    r = np.where(r.sum(1, keepdims=True) > 1, 1 - r, r)
    P = np.concatenate([(A + B + C) / 3, A + (B - A) * r[:, :1] + (C - A) * r[:, 1:]])
    W = np.concatenate([area, area])
    d = _point_tri_dist(P, pb[Tb[:, 0]], pb[Tb[:, 1]], pb[Tb[:, 2]])
    return float(W[d < tol].sum() / max(W.sum(), 1e-12))


class Piece:
    """One FM1 mesh in FM4's frame: positions, normals, uv0, lightmap uv (or None), triangles, strip (or None)."""

    def __init__(self, name, pos, nrm, uv0, lm, tris, strip):
        self.name, self.pos, self.nrm, self.uv0, self.lm, self.tris, self.strip = name, pos, nrm, uv0, lm, tris, strip


def drum_cap(pos, name):
    """The underside of a ring band (DRUM_CAPS): a fan from the band's centre to its bottom ring (FM1's positions within
    2 cm of its lowest point, in angle order), facing down. A Piece, or None."""
    y0 = pos[:, 1].min()
    ring = np.unique(np.round(pos[pos[:, 1] < y0 + 0.02], 4), axis=0)
    if len(ring) < 3:
        return None
    c = ring.mean(0)
    ring = ring[np.argsort(np.arctan2(ring[:, 2] - c[2], ring[:, 0] - c[0]))]
    cp = np.vstack([[c[0], y0, c[2]], ring])
    down = np.array([0.0, -1.0, 0.0])
    tris = []
    for i in range(len(ring)):
        a, b = 1 + i, 1 + (i + 1) % len(ring)
        g = np.cross(cp[a] - cp[0], cp[b] - cp[0])
        tris.append((0, a, b) if g @ down >= 0 else (0, b, a))
    p = Piece(name + "_underside", cp, np.tile(down, (len(cp), 1)), np.zeros((len(cp), 2)), None, tris, None)
    p.lm_ent = None
    return p


def _shift_uv(uv):
    """A tiling uv set moved by whole numbers so its minimum is in [0, 1) (the same image; a smaller uv box)."""
    return uv - np.floor(uv.min(0))


def _card_basis(pos, ai_xy):
    """Unit right vector (FM4 frame) of an upright card at `pos` facing the nearest point of the AI line."""
    q = np.array([pos[0], -pos[2]])
    k = int(((ai_xy - q) ** 2).sum(1).argmin())
    d = ai_xy[k] - q
    if np.linalg.norm(d) < 1e-6:
        d = np.array([1.0, 0.0])
    d = d / np.linalg.norm(d)
    fwd = np.array([d[0], 0.0, -d[1]])            # towards the line, FM4 frame (z = -AI y)
    right = np.cross([0.0, 1.0, 0.0], fwd)
    return right / max(np.linalg.norm(right), 1e-9), fwd


def card_pieces(m, kind, ai_xy, top=None):
    """Static upright quads for FM1's camera-facing crowd / leaf cards (lists of quads, 0 1 2 0 2 3), each facing
    the AI line, in FM4's frame."""
    vb, s, idx = m.blocks()
    n = len(vb) // s
    raw = np.frombuffer(vb, np.uint8).reshape(n, s)
    f = raw.copy().view("<f4").reshape(n, s // 4).astype(np.float64)
    if kind == "crowd":
        foot = f[:, 0:3]
        uv = fm1_uv(raw[:, 12:16].copy().view("<i2").reshape(n, 2))
        off = f[:, 8:10]
        h = np.abs(off[:, 1]).max()
        centre = foot + np.array([0.0, h, 0.0])
    else:
        A, B = f[:, 0:3], f[:, 5:8]
        uv = (raw[:, 16:20].copy().view("<i2").reshape(n, 2).astype(np.float64) + 32768) / 256.0
        off = f[:, 9:11] * TREE_CARD_SCALE
        centre = top + (A - B) * TREE_OFFSET_SCALE
    pos = np.zeros((n, 3))
    nrm = np.zeros((n, 3))
    tris = []
    seen = set()
    for t in m.triangles(idx):
        key = tuple(sorted(t))
        if key in seen:
            continue
        seen.add(key)
        tris.append(t)
    # one basis per card (its four corners share a centre)
    for v in range(n):
        p = centre[v].copy()
        p[2] = -p[2]                              # FM1 mesh frame -> FM4 render frame
        right, fwd = _card_basis(p, ai_xy)
        pos[v] = p + right * off[v, 0] + np.array([0.0, 1.0, 0.0]) * off[v, 1]
        nrm[v] = -fwd
    # a card faces the line: order each triangle so its face normal points at the line (the template is two-sided)
    out = []
    for a, b, c in tris:
        g = np.cross(pos[b] - pos[a], pos[c] - pos[a])
        out.append((a, b, c) if g @ nrm[a] >= 0 else (a, c, b))
    return Piece(m.name, pos, nrm, uv, None, out, None)


def tree_light_image():
    """The tree cards' lightmap: a grey ramp, one 4 x 4 DXT block per level, so a card's light is a lightmap u."""
    n, h = TREE_LIGHT_LEVELS, TREE_LIGHT_H
    img = np.full((h, n * 4, 4), 255, np.uint8)
    img[:, :, :3] = np.repeat(np.rint((np.arange(n) + 0.5) / n * 255), 4)[:, None].astype(np.uint8)
    return img


def tunnel_light_image(cfg):
    """The tunnel shell's lightmap: a ramp of TUNNEL_BASE to TUNNEL_PEAK through FM4's lerp(DarkColor, LightColor, lightmap), one 4 x 4
    block per level, so a vertex's light is a lightmap u."""
    so = cfg["settings_override"]
    light = np.array([float(so["LightColor"][c]) for c in "rgb"])
    dark = np.array([float(so["DarkColor"][c]) for c in "rgb"])
    n, h = TUNNEL_LIGHT_LEVELS, TUNNEL_LIGHT_H
    img = np.full((h, n * 4, 4), 255, np.uint8)
    base, peak = np.array(TUNNEL_BASE), np.array(TUNNEL_PEAK)
    for k in range(n):
        target = base + (peak - base) * (k + 0.5) / n
        x = [_gamma_inverse(float(v)) for v in np.clip((target - dark) / (light - dark), 0.0, 1.0)]
        img[:, k * 4:k * 4 + 4, :3] = np.rint(np.array(x) * 255).astype(np.uint8)
    return img


def overhead_light_image():
    """The overhead objects' lightmap: OVERHEAD_LEVEL to white, so their ends fade into the open air's white view."""
    n, h = TUNNEL_LIGHT_LEVELS, TUNNEL_LIGHT_H
    img = np.full((h, n * 4, 4), 255, np.uint8)
    v = OVERHEAD_LEVEL + (1.0 - OVERHEAD_LEVEL) * np.arange(n) / (n - 1)
    img[:, :, :3] = np.repeat(np.rint(v * 255), 4)[:, None].astype(np.uint8)
    return img


def cut_triangles(pos, nrm, uv0, tris, edge):
    """Triangles cut until no edge is over `edge` m: always the longest edge at its middle, so triangles sharing an edge cut it alike."""
    pos, nrm, uv0 = [list(a) for a in (pos, nrm, uv0)]
    mid, out, todo = {}, [], [tuple(t) for t in tris]
    while todo:
        a, b, c = todo.pop()
        L = [(np.linalg.norm(pos[x] - pos[y]), k) for k, (x, y) in enumerate(((a, b), (b, c), (c, a)))]
        d, k = max(L)
        if d <= edge:
            out.append((a, b, c))
            continue
        x, y, z = ((a, b, c), (b, c, a), (c, a, b))[k]
        key = (min(x, y), max(x, y))
        if key not in mid:
            mid[key] = len(pos)
            pos.append((pos[x] + pos[y]) / 2)
            n = nrm[x] + nrm[y]
            nrm.append(n / max(np.linalg.norm(n), 1e-9))
            uv0.append((uv0[x] + uv0[y]) / 2)
        m = mid[key]
        todo += [(x, m, z), (m, y, z)]
    return np.array(pos), np.array(nrm), np.array(uv0), out


def road_occluders(S, names, ignore=()):
    """What can stand between a road and the sun in `S` (scene_triangles): its opaque triangles, not the sky and not the FM1 meshes named in
    `ignore` (cfg "road_sun_ignore"); with each box's centre and radius."""
    ignore = set(ignore)
    use = S["opq"] & np.array([not names.get(int(i), "").startswith("skybox") and names.get(int(i), "") not in ignore for i in S["idx"]])
    occ = {k: S[k][use] for k in ("V0", "E1", "E2", "lo", "hi")}
    occ["cen"] = (occ["lo"] + occ["hi"]) / 2
    occ["rad"] = np.linalg.norm(occ["hi"] - occ["lo"], axis=1) / 2
    return occ


def road_rays(o, occ, sun):
    """For each point of (n, 3) `o`: (something opaque on the way to the sun, something within ROAD_COVER_H m straight above). With `sun` None only
    the second. In C when the library is there (fm4track_road_rays over an index of the occluders; the same answers)."""
    nat = _track_native()
    if nat is not None and len(o):
        r = nat.road_rays(np.asarray(o, np.float64), occ, sun, ROAD_COVER_H)
        if r is not None:
            if nat.CHECK:
                nat.check("road_rays", r, _road_rays_py(o, occ, sun))
            return r
    return _road_rays_py(o, occ, sun)


def _road_rays_py(o, occ, sun):
    """road_rays in numpy (the reference of the C)."""
    to_sun, cover = np.zeros(len(o), bool), np.zeros(len(o), bool)
    if not len(o):
        return to_sun, cover
    up = np.array([0.0, 1.0, 0.0])
    _u, inv = np.unique((o[:, [0, 2]] // 40.0).astype(np.int64), axis=0, return_inverse=True)
    inv = np.ravel(inv)
    for g in range(inv.max() + 1):
        idx = np.nonzero(inv == g)[0]
        q = o[idx]
        mid = q.mean(0)
        # (the group's farthest point from its mean, so no occluder a ray can meet is left out; half the box's diagonal left out
        # a few: 2 of 3,000 sun rays and 1 of 3,000 cover rays on Tokyo's map points, fast loop)
        spread = float(np.sqrt(((q - mid) ** 2).sum(1)).max()) + 1.0
        w = occ["cen"] - mid
        above = (np.hypot(w[:, 0], w[:, 2]) < occ["rad"] + spread) & (occ["hi"][:, 1] >= q[:, 1].min())
        if sun is not None:
            along = w @ sun
            sel = (np.linalg.norm(w - along[:, None] * sun, axis=1) < occ["rad"] + spread) & (along > -occ["rad"] - spread)
        for i in range(0, len(q), 64):
            c = q[i:i + 64] + [0.0, 0.4, 0.0]
            if sun is not None and sel.any():
                to_sun[idx[i:i + 64]] = np.isfinite(_ray_first(c, sun, occ["V0"][sel], occ["E1"][sel], occ["E2"][sel]))
            if above.any():
                cover[idx[i:i + 64]] = _ray_first(c, up, occ["V0"][above], occ["E1"][above], occ["E2"][above]) <= ROAD_COVER_H
    return to_sun, cover


def road_sun_points(ai_pts, occ, sun):
    """((n, 3) points across the AI line, the shade at each, 0 to 1): the rays to the sun averaged over about 6 m, so a fence, a pole or a truss casts
    no pattern of its own; anything straight above is full shade."""
    P = np.array([[p[0], p[2], -p[1]] for p in ai_pts])
    n = len(P)
    along = P[(np.arange(n) + 1) % n] - P[np.arange(n) - 1]
    along[:, 1] = 0.0
    along /= np.maximum(np.linalg.norm(along, axis=1, keepdims=True), 1e-9)
    side = np.c_[along[:, 2], np.zeros(n), -along[:, 0]]
    across = np.arange(-ROAD_NEAR, ROAD_NEAR + 1.0, 2.0)
    pts = (P[:, None, :] + side[:, None, :] * across[None, :, None]).reshape(-1, 3)
    to_sun, cover = road_rays(pts, occ, sun)
    field = (to_sun | cover).reshape(n, len(across)).astype(np.float64)
    wide = np.pad(field, ((0, 0), (1, 1)), mode="edge")
    field = (wide[:, :-2] + wide[:, 1:-1] + wide[:, 2:]) / 3.0
    field = (np.roll(field, 1, 0) + field + np.roll(field, -1, 0)) / 3.0
    field = field.ravel()
    field[cover] = 1.0
    return pts, field


def cut_along(pos, nrm, uv, tris, shaded):
    """(pos, nrm, uv, (n, 3) triangles out of `shaded`, (m, 3) triangles in it): `tris` cut along the line where the test `shaded` (points -> bools)
    changes, found on each edge by halving, so the shadow's edge is that line and not the triangles' outline. Triangles sharing an edge cut it alike."""
    tris = tris.reshape(-1, 3)
    s = np.zeros(len(pos), bool)
    used = np.unique(tris)
    if len(used):
        s[used] = shaded(pos[used])
    k = s[tris].sum(1)
    mix = tris[(k > 0) & (k < 3)]
    if not len(mix):
        return pos, nrm, uv, tris[k == 0], tris[k == 3]
    # each mixed triangle turned so its first corner is the one alone on its side
    alone_shaded = k[(k > 0) & (k < 3)] == 1
    first = np.argmax(s[mix] == alone_shaded[:, None], axis=1)
    i = np.arange(len(mix))
    a, b, c = mix[i, first], mix[i, (first + 1) % 3], mix[i, (first + 2) % 3]
    ends = np.vstack([np.c_[a, b], np.c_[a, c]])
    keys, inv = np.unique(np.sort(ends, axis=1), axis=0, return_inverse=True)
    inv = np.ravel(inv)
    from_v, to_v = keys[:, 0].copy(), keys[:, 1].copy()
    flip = s[from_v]
    from_v[flip], to_v[flip] = keys[flip, 1], keys[flip, 0]       # from the sunlit end
    lo, hi = np.zeros(len(keys)), np.ones(len(keys))
    for _ in range(ROAD_EDGE_STEPS):
        t = (lo + hi) / 2
        q = shaded(pos[from_v] + (pos[to_v] - pos[from_v]) * t[:, None])
        hi, lo = np.where(q, t, hi), np.where(q, lo, t)
    t = ((lo + hi) / 2)[:, None]
    n = nrm[from_v] + (nrm[to_v] - nrm[from_v]) * t
    base = len(pos)
    pos = np.vstack([pos, pos[from_v] + (pos[to_v] - pos[from_v]) * t])
    nrm = np.vstack([nrm, n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)])
    uv = np.vstack([uv, uv[from_v] + (uv[to_v] - uv[from_v]) * t])
    ab, ac = base + inv[:len(mix)], base + inv[len(mix):]
    corner, quad = np.c_[a, ab, ac], np.vstack([np.c_[ab, b, c], np.c_[ab, c, ac]])
    twice = np.r_[alone_shaded, alone_shaded]
    return (pos, nrm, uv,
            np.vstack([tris[k == 0], corner[~alone_shaded], quad[twice]]),
            np.vstack([tris[k == 3], corner[alone_shaded], quad[~twice]]))


def road_parts(pos, nrm, uv0, lm, tris, strip, seed, fade=True):
    """[(template, pos, nrm, uv0, lm, tris, strip)] of a flat street mesh (cfg "road_shadows"): "road" receives the cars' sun shadows, "opaque" does
    not. FM4's shadow knows only the cars, so what the sun does not reach is left out here, by road_sun_points' map, and nothing with anything
    straight above receives them. Triangles the edge of the sun crosses are cut into cells and those along it (cut_along), so the edge is a line of
    its own, not the mesh's. Beyond ROAD_NEAR m of the line nothing receives them."""
    pos = np.asarray(pos, float)
    cov = _ROAD_COVER
    a, b = pos.min(0), pos.max(0)
    box = np.maximum(np.maximum(a[[0, 2]] - cov["pts"][:, [0, 2]], cov["pts"][:, [0, 2]] - b[[0, 2]]), 0.0)
    local = np.hypot(box[:, 0], box[:, 1]) < ROAD_NEAR + ROAD_COARSE
    if not local.any():
        return [("opaque", pos, nrm, uv0, lm, tris, strip)]
    near_pts, near_shade = cov["pts"][local], cov["shade"][local]

    def shade_at(q):
        """The map's value (0 sun .. 1 shade) at each point of `q`, from its six nearest points in 3D (the back straight crosses above
        the tunnel): the nearest first (equal distances by number), weights 1 / (d + 0.5), the sums left to right. In C when the library
        is there (fm4track_shade_at, the same values)."""
        q = np.asarray(q, np.float64)
        k = min(6, len(near_pts))
        nat = _track_native()
        if nat is not None and len(q):
            r = nat.shade_at(q, near_pts, near_shade, k)
            if r is not None:
                if nat.CHECK:
                    nat.check("shade_at", r, _shade_at_py(q, near_pts, near_shade, k))
                return r
        return _shade_at_py(q, near_pts, near_shade, k)

    def in_shade(q):
        return shade_at(q) > 0.5

    def line_gap(q):
        d = np.full(len(q), 1e9)
        for i in range(0, len(q), 256):
            d[i:i + 256] = np.sqrt(((q[i:i + 256, None, :] - near_pts[None, :, :]) ** 2).sum(2)).min(1)
        return d

    def corners(p, t):
        """(m, 4) of a test at each triangle's three corners and its centre."""
        return np.concatenate([p[t].reshape(-1, 3), p[t].mean(1)])

    def split(v, m):
        return np.c_[v[:3 * m].reshape(-1, 3), v[3 * m:]]

    uv = np.c_[uv0, lm] if lm is not None else np.asarray(uv0)
    T0 = np.array(tris, int)
    reach = np.linalg.norm(pos[T0] - pos[T0].mean(1, keepdims=True), axis=2).max(1)
    near = line_gap(pos[T0].mean(1)) - reach < 1.0
    # coarsely first: only the triangles the sun's edge crosses go on to cells, or a large ground mesh would outgrow an object
    gp, gn, gu, gt = cut_triangles(pos, np.asarray(nrm), uv, [tuple(x) for x in T0[near].tolist()], ROAD_COARSE)
    T1 = np.array(gt, int).reshape(-1, 3)
    m = len(T1)
    if _ROAD_FADE and fade:
        return _road_parts_fade(pos, nrm, uv0, lm, uv, T0, near, gp, gn, gu, T1, shade_at, corners, split, cov)
    shade = split(in_shade(corners(gp, T1)), m) if m else np.zeros((0, 4), bool)
    dark = shade.all(1)
    lit = ~shade.any(1)
    if lit.any():
        # the map's points are 2 m apart: a thin roof between them is seen by the triangle's own rays
        lit[lit] = ~split(road_rays(corners(gp, T1[lit]), cov["occ"], None)[1], int(lit.sum())).any(1)
    cp, cn, cu, ct = cut_triangles(gp, gn, gu, [tuple(x) for x in T1[~dark & ~lit].tolist()], ROAD_CELL)
    T = np.array(ct, int).reshape(-1, 3)
    cp, cn, cu, T_lit, T_dark = cut_along(cp, cn, cu, T, lambda q: in_shade(q) | road_rays(q, cov["occ"], None)[1])
    out = []
    # (_ROAD_FAR_OWN, cfg "road_far_own_vertices": the triangles away from the line on the mesh's own vertices; without it
    # they are listed with the cut arrays' vertices, which their indices do not address - a side road or a large ground
    # mesh reaching far from the line then draws them on the wrong vertices. Off for the tracks built that way, frozen,
    # which stay as they are)
    far = T0[~near]
    rest = [T_dark, T1[dark]] if _ROAD_FAR_OWN else [T_dark, T1[dark], far]
    for tk, sel in (("road", np.vstack([T_lit, T1[lit]])), ("opaque", np.vstack(rest))):
        for k in range(0, len(sel), 20000):
            used, inv = np.unique(sel[k:k + 20000], return_inverse=True)
            out.append((tk, cp[used], cn[used], cu[used][:, :2], cu[used][:, 2:] if lm is not None else None, [tuple(x) for x in inv.reshape(-1, 3).tolist()], None))
    if _ROAD_FAR_OWN and len(far):
        pos_, nrm_, uv_ = pos, np.asarray(nrm), np.asarray(uv)
        for k in range(0, len(far), 20000):
            used, inv = np.unique(far[k:k + 20000], return_inverse=True)
            out.append(("opaque", pos_[used], nrm_[used], uv_[used][:, :2], uv_[used][:, 2:] if lm is not None else None,
                        [tuple(x) for x in inv.reshape(-1, 3).tolist()], None))
    return out


def _shade_at_py(q, pts, shade, k):
    """road_parts' shade_at in numpy (the reference of the C): per point of `q` the k nearest of `pts` (by distance, then number),
    w = 1 / (d + 0.5), sum(w shade) / sum(w), each sum left to right from the nearest."""
    out = np.zeros(len(q))
    for i in range(0, len(q), 256):
        d = ((q[i:i + 256, None, :] - pts[None, :, :]) ** 2).sum(2)
        nn = np.argsort(d, axis=1, kind="stable")[:, :k]
        w = 1.0 / (np.take_along_axis(d, nn, 1) + 0.5)
        s = shade[nn]
        num, den = np.zeros(len(d)), np.zeros(len(d))
        for a in range(k):
            num = num + w[:, a] * s[:, a]
            den = den + w[:, a]
        out[i:i + 256] = num / den
    return out


def _road_parts_fade(pos, nrm, uv0, lm, uv, T0, near, gp, gn, gu, T1, shade_at, corners, split, cov):
    """road_parts with cfg "road_shade_fade" (_ROAD_FADE): the street where the sun map is past 0.5 + h stays off the
    receiving effect as before; under 0.5 - h it receives as before ("road", the lifted lightmap); between, a band about 3.6 m wide
    across the old cut, it receives on a fading lightmap ("roadfade", road_fade_pieces): a car's shadow fades out as it runs into
    a building's shade instead of stopping on a line. The 8th field of a "roadfade" part is each vertex's fade, 1 (full) to 0."""
    h = float(_ROAD_FADE)
    m = len(T1)

    def cover(q):
        return road_rays(q, cov["occ"], None)[1]

    def dark_(q):
        return (shade_at(q) >= 0.5 + h) | cover(q)

    def part_lit_(q):
        return shade_at(q) > 0.5 - h
    if m:
        c = corners(gp, T1)
        s_ = shade_at(c)
        dark = split(s_ >= 0.5 + h, m).all(1)
        lit = ~split(s_ > 0.5 - h, m).any(1)
    else:
        dark = lit = np.zeros(0, bool)
    if lit.any():
        lit[lit] = ~split(cover(corners(gp, T1[lit])), int(lit.sum())).any(1)
    cp, cn, cu, ct = cut_triangles(gp, gn, gu, [tuple(x) for x in T1[~dark & ~lit].tolist()], ROAD_CELL)
    T = np.array(ct, int).reshape(-1, 3)
    cp, cn, cu, T_rest, T_dark = cut_along(cp, cn, cu, T, dark_)
    cp, cn, cu, T_lit, T_band = cut_along(cp, cn, cu, T_rest, part_lit_)
    out = []
    far = T0[~near]
    rest = [T_dark, T1[dark]] if _ROAD_FAR_OWN else [T_dark, T1[dark], far]
    for tk, sel in (("road", np.vstack([T_lit, T1[lit]])), ("roadfade", T_band), ("opaque", np.vstack(rest))):
        for k in range(0, len(sel), 20000):
            used, inv = np.unique(sel[k:k + 20000], return_inverse=True)
            part = (tk, cp[used], cn[used], cu[used][:, :2], cu[used][:, 2:] if lm is not None else None,
                    [tuple(x) for x in inv.reshape(-1, 3).tolist()], None)
            if tk == "roadfade":
                part += (np.clip((0.5 + h - shade_at(cp[used])) / (2 * h), 0.0, 1.0),)
            out.append(part)
    if _ROAD_FAR_OWN and len(far):
        pos_, nrm_, uv_ = pos, np.asarray(nrm), np.asarray(uv)
        for k in range(0, len(far), 20000):
            used, inv = np.unique(far[k:k + 20000], return_inverse=True)
            out.append(("opaque", pos_[used], nrm_[used], uv_[used][:, :2], uv_[used][:, 2:] if lm is not None else None,
                        [tuple(x) for x in inv.reshape(-1, 3).tolist()], None))
    return out


def _bake_mask(pos, T, pts):
    """Bool per triangle of `T`: its centre within ROAD_NEAR of the baked stretch's line points `pts` (x, z in FM4's frame)."""
    c = np.asarray(pos, float)[T].mean(1)[:, [0, 2]]
    near = np.zeros(len(T), bool)
    lo, hi = pts.min(0) - ROAD_NEAR, pts.max(0) + ROAD_NEAR
    cand = np.nonzero(np.all((c >= lo) & (c <= hi), axis=1))[0]
    for i in range(0, len(cand), 1024):
        k = cand[i:i + 1024]
        near[k] = (((c[k, None, :] - pts[None, :, :]) ** 2).sum(2) <= ROAD_NEAR * ROAD_NEAR).any(1)
    return near


def _bake_heights_py(A, B, C, x0, z0, t, w, h, y):
    """fm4track_bake_heights in numpy (the reference of the C): the street's height over each texel of the (h, w) grid `y` (in
    place), the highest triangle whose barycentric u, v by x, z lie within 0.02 of it."""
    for a, b, c in zip(A, B, C):
        d = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2])
        if abs(d) < 1e-12:
            continue
        xs, zs = (a[0], b[0], c[0]), (a[2], b[2], c[2])
        i0, i1 = max(int(np.floor((min(xs) - x0) / t)), 0), min(int(np.floor((max(xs) - x0) / t)) + 1, w - 1)
        j0, j1 = max(int(np.floor((min(zs) - z0) / t)), 0), min(int(np.floor((max(zs) - z0) / t)) + 1, h - 1)
        if i0 > i1 or j0 > j1:
            continue
        gx = x0 + (np.arange(i0, i1 + 1, dtype=np.float64) + 0.5) * t
        gz = z0 + (np.arange(j0, j1 + 1, dtype=np.float64) + 0.5) * t
        gx, gz = np.meshgrid(gx, gz)
        u = ((gx - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (gz - a[2])) / d
        v = ((b[0] - a[0]) * (gz - a[2]) - (gx - a[0]) * (b[2] - a[2])) / d
        m = (u >= -0.02) & (v >= -0.02) & (u + v <= 1.02)
        if m.any():
            yy = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1])
            sub = y[j0:j1 + 1, i0:i1 + 1]
            sub[m] = np.maximum(sub[m], yy[m])
    return y


def _bake_heights(A, B, C, x0, z0, t, w, h):
    y = np.full((h, w), -np.inf)
    nat = _track_native()
    if nat is not None:
        r = nat.bake_heights(A, B, C, x0, z0, t, w, h, y)
        if r is not None:
            if nat.CHECK:
                nat.check("bake_heights", r, _bake_heights_py(A, B, C, x0, z0, t, w, h, np.full((h, w), -np.inf)))
            return r
    return _bake_heights_py(A, B, C, x0, z0, t, w, h, y)


def _bake_ids_py(A, B, C, x0, z0, t, w, h):
    """fm4track_bake_ids in numpy (the reference of the C): _bake_heights_py's rule, and the triangle each texel takes with its
    u, v there (a triangle above the height the texel has; of equal heights the first stays). (heights, ids, u, v)."""
    y = np.full((h, w), -np.inf)
    ids = np.full((h, w), -1, np.int64)
    bu, bv = np.zeros((h, w)), np.zeros((h, w))
    for k, (a, b, c) in enumerate(zip(A, B, C)):
        d = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2])
        if abs(d) < 1e-12:
            continue
        xs, zs = (a[0], b[0], c[0]), (a[2], b[2], c[2])
        i0, i1 = max(int(np.floor((min(xs) - x0) / t)), 0), min(int(np.floor((max(xs) - x0) / t)) + 1, w - 1)
        j0, j1 = max(int(np.floor((min(zs) - z0) / t)), 0), min(int(np.floor((max(zs) - z0) / t)) + 1, h - 1)
        if i0 > i1 or j0 > j1:
            continue
        gx = x0 + (np.arange(i0, i1 + 1, dtype=np.float64) + 0.5) * t
        gz = z0 + (np.arange(j0, j1 + 1, dtype=np.float64) + 0.5) * t
        gx, gz = np.meshgrid(gx, gz)
        u = ((gx - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (gz - a[2])) / d
        v = ((b[0] - a[0]) * (gz - a[2]) - (gx - a[0]) * (b[2] - a[2])) / d
        m = (u >= -0.02) & (v >= -0.02) & (u + v <= 1.02)
        if m.any():
            yy = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1])
            sub = y[j0:j1 + 1, i0:i1 + 1]
            up = m & (yy > sub)
            sub[up] = yy[up]
            ids[j0:j1 + 1, i0:i1 + 1][up] = k
            bu[j0:j1 + 1, i0:i1 + 1][up] = u[up]
            bv[j0:j1 + 1, i0:i1 + 1][up] = v[up]
    return y, ids, bu, bv


def _bake_ids(A, B, C, x0, z0, t, w, h):
    nat = _track_native()
    if nat is not None:
        r = nat.bake_ids(A, B, C, x0, z0, t, w, h)
        if r is not None:
            if nat.CHECK:
                nat.check("bake_ids", tuple(r), tuple(_bake_ids_py(A, B, C, x0, z0, t, w, h)))
            return r
    return _bake_ids_py(A, B, C, x0, z0, t, w, h)


def _bake_reach_py(seed, want, y, rad, dz):
    """fm4track_bake_reach in numpy (the reference of the C): per texel of `want`, the distance in texels to the nearest of
    `seed` within `rad` whose height `y` is within dz of its own (integer squares, one square root), else rad; 0 elsewhere."""
    h, w = seed.shape
    big = rad * rad + 1
    best = np.full((h, w), big, np.int64)
    if want.any():
        jj, ii = np.nonzero(want)
        j0, j1, i0, i1 = jj.min(), jj.max() + 1, ii.min(), ii.max() + 1
        sub = best[j0:j1, i0:i1]
        for dy in range(-rad, rad + 1):
            for dx in range(-rad, rad + 1):
                d2 = dy * dy + dx * dx
                if d2 > rad * rad:
                    continue
                # seed at (j + dy, i + dx) for the window's texels (outside the grid: none)
                s = np.zeros(sub.shape, bool)
                ya, yb = max(j0 + dy, 0), min(j1 + dy, h)
                xa, xb = max(i0 + dx, 0), min(i1 + dx, w)
                if ya < yb and xa < xb:
                    own = y[ya - dy:yb - dy, xa - dx:xb - dx]
                    s[ya - dy - j0:yb - dy - j0, xa - dx - i0:xb - dx - i0] = seed[ya:yb, xa:xb] & (np.abs(y[ya:yb, xa:xb] - own) <= dz)
                np.minimum(sub, np.where(s, d2, big), out=sub)
    out = np.where(best <= rad * rad, np.sqrt(best.astype(np.float64)), float(rad))
    return np.where(want, out, 0.0)


def _bake_reach(seed, want, y, rad, dz):
    nat = _track_native()
    if nat is not None:
        r = nat.bake_reach(seed, want, y, rad, dz)
        if r is not None:
            if nat.CHECK:
                nat.check("bake_reach", r, _bake_reach_py(seed, want, y, rad, dz))
            return r
    return _bake_reach_py(seed, want, y, rad, dz)


def _bake_blur_py(a, k):
    """fm4track_bake_blur in numpy (the reference of the C): down the columns, then along the rows, outside 0, each sum left to
    right over the taps."""
    r = len(k) // 2
    h, w = a.shape
    tmp = np.zeros_like(a)
    for q in range(len(k)):
        s = q - r
        src = np.zeros_like(a)
        if s >= 0:
            src[:h - s] = a[s:]
        else:
            src[-s:] = a[:h + s]
        tmp = tmp + k[q] * src
    out = np.zeros_like(a)
    for q in range(len(k)):
        s = q - r
        src = np.zeros_like(a)
        if s >= 0:
            src[:, :w - s] = tmp[:, s:]
        else:
            src[:, -s:] = tmp[:, :w + s]
        out = out + k[q] * src
    return out


def _bake_blur(a, k):
    nat = _track_native()
    if nat is not None:
        r = nat.bake_blur(a, k)
        if r is not None:
            if nat.CHECK:
                nat.check("bake_blur", r, _bake_blur_py(a, k))
            return r
    return _bake_blur_py(a, k)


def _is_bake(l):
    return isinstance(l, tuple) and len(l) > 0 and l[0] == "roadbake"


def _bake_page(lo, hi, tris, texel, kern, occ, sun, roof=None, low=False):
    """One baked page over the box lo..hi (x, z): (x0, z0, side, texel, the sun seen from each texel blurred, street texels, the
    sun's share, the roof's ramp). Its texels sit on the world's lattice of `texel`, and its sums run over a margin of the kernel's
    reach from every baked triangle there, so two pages give the same value at the same place (no seam where they meet).
    `roof` (cfg "tunnel_ramp", road_bake_pieces): {"roofed" the street under a roof, "street" the street's triangles with a light of
    their own, both also with their heights negated ("_neg"), "ramp" m, "light" (triangle numbers, u, v) -> the roof's level}; the
    ramp is None without it, else (s, level): per texel under a roof how far (0..1, smoothstep) its light has gone from the bake to
    the roof's own (the depth under the roof over "ramp", from the nearest street texel in the open), and that level (nan where
    none). The margin then reaches "ramp" too. A page of the open street (`low` False) is as before but for its texels under a roof's
    edge; a page of the street under a roof (`low`) takes the lowest street at each texel (a road crossing above a tunnel is not
    its floor), the open street's texels in its blur as the open street's pages have them, so the two agree at a mouth."""
    A, B, C, bl, bh = tris
    t = texel
    pad = 2
    while True:
        # (the corner on a lattice of ROAD_BAKE_ALIGN texels: two pages' DXT blocks and their first mips fall on the same texels)
        step = ROAD_BAKE_ALIGN * t
        x0 = np.floor((lo[0] - pad * t) / step) * step
        z0 = np.floor((lo[1] - pad * t) / step) * step
        w = int(np.ceil((hi[0] - x0) / t)) + pad
        h = int(np.ceil((hi[1] - z0) / t)) + pad
        side = 1 << int(np.ceil(np.log2(max(w, h, 64))))
        if side <= ROAD_BAKE_MAX_SIDE:
            break
        t *= 2.0
    r = len(kern) // 2
    reach = 0 if roof is None else int(np.ceil(float(roof["ramp"]) / t))
    gap = 0 if roof is None else int(np.ceil(ROAD_BAKE_ROOF_GAP / t))
    m_ = max(r, reach + 2 * gap + 1) if roof is not None else r
    gx0, gz0, gs = x0 - m_ * t, z0 - m_ * t, side + 2 * m_
    gx1, gz1 = gx0 + gs * t, gz0 + gs * t

    def near(T5):
        return (T5[4][:, 0] >= gx0) & (T5[3][:, 0] <= gx1) & (T5[4][:, 1] >= gz0) & (T5[3][:, 1] <= gz1)

    def heights(T5):
        sel = near(T5)
        return _bake_heights(np.ascontiguousarray(T5[0][sel]), np.ascontiguousarray(T5[1][sel]), np.ascontiguousarray(T5[2][sel]),
                             gx0, gz0, t, gs, gs)
    def negated(T5):
        sel = near(T5)
        return -_bake_heights(np.ascontiguousarray(T5[0][sel]), np.ascontiguousarray(T5[1][sel]), np.ascontiguousarray(T5[2][sel]),
                              gx0, gz0, t, gs, gs)
    if not low:
        ys = heights(tris)
        have = np.isfinite(ys)
        every = have
    else:
        # the lowest street: the open street's and the roof's floor by their heights negated (the highest of those); the open
        # street's texels (within 0.5 m of the floor's height where both are) count in the blur, as on the open street's pages
        y_open, y_roof = negated(roof["tris_neg"]), negated(roof["roofed_neg"])
        ys = np.fmin(y_open, y_roof)
        every = np.isfinite(ys)
        have = np.isfinite(y_open) & (y_open <= y_roof + 0.5)
    jj, ii = np.nonzero(every)
    lit = np.zeros((gs, gs))
    cov = np.zeros((gs, gs), bool)
    if len(jj):
        pts = np.c_[gx0 + (ii + 0.5) * t, ys[jj, ii], gz0 + (jj + 0.5) * t]
        to_sun, cover = road_rays(pts, occ, sun)
        lit[jj, ii] = (~(to_sun | cover)).astype(float)
        cov[jj, ii] = cover
    num = _bake_blur(lit * have, kern)
    den = _bake_blur(have.astype(float), kern)
    win = (slice(m_, m_ + side), slice(m_, m_ + side))
    wsun = np.where(den > 1e-6, num / np.maximum(den, 1e-6), 0.0)[win]
    inner = have[win]
    share = float(lit[win][inner].mean()) if inner.any() else 0.0
    ramp = None
    if roof is not None:
        want = np.zeros((gs, gs), bool)
        want[win] = (every & cov)[win]
        s = np.zeros((side, side))
        level = np.full((side, side, 3), np.nan)
        if want.any():
            # (a way out on the street's own level: the open street above a tunnel's wall is not its mouth; and the open street
            # "gap" m from any roof: a slot in a roof is not, the depth counted from there less the gap)
            y_ = np.where(every, ys, 0.0)
            open_ = every & ~cov
            if gap:
                open_ &= _bake_reach(every & cov, open_, y_, gap, ROAD_BAKE_ROOF_DZ) >= gap
            depth = np.maximum(_bake_reach(open_, want, y_, reach + gap, ROAD_BAKE_ROOF_DZ)[win] - gap, 0.0) * t
            s = np.clip(depth / float(roof["ramp"]), 0.0, 1.0)
            s = s * s * (3.0 - 2.0 * s)
            s[~want[win]] = 0.0
            St = roof["street_neg" if low else "street"]
            sel = np.nonzero(near(St))[0]
            if len(sel) and (s > 0).any():
                _y, ids, bu, bv = _bake_ids(np.ascontiguousarray(St[0][sel]), np.ascontiguousarray(St[1][sel]),
                                            np.ascontiguousarray(St[2][sel]), gx0, gz0, t, gs, gs)
                ids, bu, bv = ids[win], bu[win], bv[win]
                k = (s > 0) & (ids >= 0)
                if k.any():
                    level[k] = roof["light"](sel[ids[k]], bu[k], bv[k])
        ramp = (s, level)
    return x0, z0, side, t, wsun, int(inner.sum()), share, ramp


def _roof_light(pieces, arc, colq, sc):
    """cfg "tunnel_ramp": (the street's triangles with a light of their own (A, B, C, low, high), a function (triangle numbers, u,
    v) -> the bake's level giving each such spot its light of today). Today the street under a roof is "opaque", its light
    lerp(Dark, Light, its own lightmap) (FM1's, bilinear in linear light; an atlas page's at its edge, a wrapping one wrapped; "white" /
    "grey" a level of their own); baked, colour x lerp(Dark, Light, level): level = (light / colour - Dark) / (Light - Dark), held
    under ShadowColor so no car's shadow shows under the roof (the cap only darkens above it)."""
    dark, light = _ROAD_LIFT["dark"], _ROAD_LIFT["light"]
    srcs, keys, As, Bs, Cs, Ls, which = [], {}, [], [], [], [], []
    cache = {}
    for p in pieces:
        kind = getattr(p, "lm_kind", None)
        if kind in ("white", "grey"):
            src = ("solid", _gamma_read(np.array((255, 255, 255) if kind == "white" else GREY_LIGHTMAP, float) / 255.0))
        elif p.lm is not None and p.lm_ent is not None and arc is not None:
            if p.lm_ent not in cache:
                fmt, w, h, levels = texture_chain(arc.data(p.lm_ent))
                cache[p.lm_ent] = _gamma_read(decode_dxt_np(levels[0], w, h, fmt)[..., :3].astype(np.float64) / 255.0)
            src = ("map", p.lm_ent, kind != "atlas")
        else:
            continue
        if src[:2] not in keys:
            keys[src[:2]] = len(srcs)
            srcs.append(src)
        P = np.asarray(p.pos, float)
        T = np.array(p.tris, int).reshape(-1, 3)
        As.append(P[T[:, 0]]); Bs.append(P[T[:, 1]]); Cs.append(P[T[:, 2]])
        Ls.append(np.zeros((len(T), 3, 2)) if p.lm is None else np.asarray(p.lm, float)[T])
        which.append(np.full(len(T), keys[src[:2]]))
    if not As:
        e = np.zeros((0, 3)); e2 = np.zeros((0, 2))
        return (e, e, e, e2, e2), None
    A, B, C = (np.ascontiguousarray(np.concatenate(x)) for x in (As, Bs, Cs))
    Luv, src_of = np.concatenate(Ls), np.concatenate(which)

    def sample(img, uv, wrap):
        h, w = img.shape[:2]
        x = uv[:, 0] * w - 0.5
        y = uv[:, 1] * h - 0.5
        x0, y0 = np.floor(x).astype(np.int64), np.floor(y).astype(np.int64)
        fx, fy = (x - x0)[:, None], (y - y0)[:, None]

        def at(xx, yy):
            if wrap:
                return img[yy % h, xx % w]
            return img[np.clip(yy, 0, h - 1), np.clip(xx, 0, w - 1)]
        return (at(x0, y0) * (1 - fx) * (1 - fy) + at(x0 + 1, y0) * fx * (1 - fy)
                + at(x0, y0 + 1) * (1 - fx) * fy + at(x0 + 1, y0 + 1) * fx * fy)

    def level(k, u, v):
        L3 = Luv[k]
        uv = L3[:, 0] + u[:, None] * (L3[:, 1] - L3[:, 0]) + v[:, None] * (L3[:, 2] - L3[:, 0])
        lin = np.zeros((len(k), 3))
        for i, src in enumerate(srcs):
            m = src_of[k] == i
            if not m.any():
                continue
            lin[m] = src[1][None, :] if src[0] == "solid" else sample(cache[src[1]], uv[m], src[2])
        lit = dark + (light - dark) * lin
        return np.clip((lit / colq - dark) / (light - dark), 0.0, sc)
    lo = np.minimum(np.minimum(A, B), C)[:, [0, 2]]
    hi = np.maximum(np.maximum(A, B), C)[:, [0, 2]]
    return (A, B, C, lo, hi), level


def road_bake_pieces(groups, rep, arc=None):
    """cfg "road_bake": a baked page per tile of the street's pieces, and their lightmap uv (the page's x, z) and vertex colours.
    A texel's light: lerp(ShadowColor, sun, w) in the lerp's units, w the sun seen from the street there (rays to the sun and the
    straight-up rule, road_rays in C), blurred over "blur" m: the buildings' own shade with a soft edge, at the level a car's shadow
    is capped at, so the shadow merges into it. The heights and the blur in C (fm4track_bake_heights / _blur), the pages in
    parallel (bake_jobs; the same pages in any order). With "tunnel_ramp" (m) the street under a roof or deck is baked too: from
    the mouth its light goes over that depth (smoothstep) from the bake's to the roof's own of today (_roof_light; the depth and
    the triangle under each texel in C, fm4track_bake_reach / _ids), so the shade deepens into a tunnel instead of meeting its
    light on a line; a sun edge at a mouth stays as sharp as before (the open street's texels keep their light). Returns
    {page key: RGBA}."""
    cfg = _ROAD_BAKE
    pages = collections.OrderedDict()
    for (tk, d, l, tile), ps in groups.items():
        if _is_bake(l):
            pages.setdefault(l, []).extend(ps)
    if not pages or _ROAD_COVER is None:
        return {}
    texel, blur = float(cfg["texel"]), float(cfg["blur"])
    sc = _ROAD_LIFT["shadow"]
    sun_lv = np.asarray(cfg["sun"], float)
    colour = np.asarray(cfg["colour"], float)
    col8 = np.clip(np.rint(255.0 * colour / lift_gain()), 1, 255).astype(np.uint8)

    def tri_arrays(pieces):
        allA, allB, allC = [], [], []
        for p in pieces:
            P = np.asarray(p.pos, float)
            T = np.array(p.tris, int).reshape(-1, 3)
            allA.append(P[T[:, 0]]); allB.append(P[T[:, 1]]); allC.append(P[T[:, 2]])
        if not allA:
            e = np.zeros((0, 3))
            return e, e, e, np.zeros((0, 2)), np.zeros((0, 2))
        A, B, C = (np.ascontiguousarray(np.concatenate(x)) for x in (allA, allB, allC))
        return A, B, C, np.minimum(np.minimum(A, B), C)[:, [0, 2]], np.maximum(np.maximum(A, B), C)[:, [0, 2]]
    every = [p for ps in pages.values() for p in ps]
    tris = tri_arrays([p for p in every if not getattr(p, "roofed", False)])
    roof = None
    if cfg.get("tunnel_ramp"):
        street, light_fn = _roof_light([p for p in every if not getattr(p, "paint", False)], arc,
                                       col8.astype(float) * lift_gain() / 255.0, sc)
        under_ = tri_arrays([p for p in every if getattr(p, "roofed", False)])

        def neg(T5):
            return tuple(np.ascontiguousarray(x * [1.0, -1.0, 1.0]) for x in T5[:3]) + tuple(T5[3:])
        roof = {"roofed": under_, "roofed_neg": neg(under_), "tris_neg": neg(tris), "street": street, "street_neg": neg(street),
                "ramp": float(cfg["tunnel_ramp"]), "light": light_fn}
        if light_fn is None:
            roof = None
    sig = max(blur / texel, 0.5)
    kern = np.exp(-0.5 * (np.arange(-int(3 * sig), int(3 * sig) + 1) / sig) ** 2)
    kern = kern / kern.sum()
    occ, sun = _ROAD_COVER["occ"], _ROAD_COVER["sun"]
    boxes = []
    for l, ps in pages.items():
        P = np.concatenate([np.asarray(p.pos, float) for p in ps])
        boxes.append(((P[:, 0].min(), P[:, 2].min()), (P[:, 0].max(), P[:, 2].max())))
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(max_workers=max(1, bake_jobs())) as ex:
        done = list(ex.map(lambda a: _bake_page(a[0][0], a[0][1], tris, texel, kern, occ, sun, roof, len(a[1]) > 2 and roof is not None),
                           zip(boxes, pages)))
    out, texels, sunny, sides, roofed, under_texels = {}, 0, 0.0, Counter(), 0, 0
    for (l, ps), (x0, z0, side, t, wsun, n, share, ramp) in zip(pages.items(), done):
        lv = sc[None, None, :] + (sun_lv - sc)[None, None, :] * wsun[..., None]
        if ramp is not None:
            s, level = ramp
            k = (s > 0) & np.isfinite(level[..., 0])
            lv[k] = lv[k] + (level[k] - lv[k]) * s[k][:, None]
            roofed += int(k.sum())
        img = np.full((side, side, 4), 255, np.uint8)
        img[..., :3] = np.rint(_gamma_inverse_np(np.clip(lv, 0.0, 1.0)) * 255.0).astype(np.uint8)
        out[l] = img
        W = side * t
        for p in ps:
            P = np.asarray(p.pos, float)
            p.lm = np.c_[(P[:, 0] - x0) / W, (P[:, 2] - z0) / W]
            p.colour = np.c_[np.full(len(P), 255, np.uint8), np.tile(col8, (len(P), 1))]
        if len(l) > 2:
            under_texels += n       # (a roof's page: its open street's texels are the open pages' too)
        else:
            texels += n
            sunny += share * n
        sides[(side, t)] += 1
        if _ROAD_BAKE.get("keep") is not None:
            _ROAD_BAKE["keep"][l] = (x0, z0, side, t, wsun) + ((lv, ramp[0]) if ramp is not None else ())     # (offline checks)
    under = "" if roof is None else (f"; under a roof {len(roof['roofed'][0]):,} triangles on {sum(len(l) > 2 for l in out)} pages of "
                                     f"their own, {roofed:,} texels on a ramp of {float(cfg['tunnel_ramp']):g} m into the roof's own light")
    log(rep, f"road bake: {len(every)} pieces, {len(tris[0]) + (0 if roof is None else len(roof['roofed'][0])):,} triangles on {len(out)} "
             f"pages ({', '.join(f'{c} of {s} x {s} at {t:g} m' for (s, t), c in sorted(sides.items()))}), {texels:,} street texels, "
             f"the sun on {sunny / max(texels, 1):.1%} of them{under}")
    return out


def road_fade_image():
    """cfg "road_shade_fade": the band's lightmap, a ramp along u from ShadowColor (a car's shadow caps nothing there: none shows) to
    the lifted street's top (ROAD_LIFT_TOP, the shadow at its full strength), as the gamma fetch reads it, ROAD_FADE_TEXELS wide and
    smooth (bilinear between texel centres; road_fade_pieces puts a vertex's level at u = (0.5 + w (n - 1)) / n)."""
    sc, top = _ROAD_LIFT["shadow"], np.asarray(_ROAD_LIFT.get("top", ROAD_LIFT_TOP), float)
    n = ROAD_FADE_TEXELS
    w = np.arange(n) / (n - 1)
    lv = sc[None, :] + (top - sc)[None, :] * w[:, None]
    img = np.full((4, n, 4), 255, np.uint8)
    img[:, :, :3] = np.rint(_gamma_inverse_np(np.clip(lv, 0.0, 1.0)) * 255.0).astype(np.uint8)[None]
    return img


def road_fade_level(w):
    """The level (linear, per channel) the ramp's texel at w (0..1) reads as, as road_fade_image encodes it."""
    sc, top = _ROAD_LIFT["shadow"], np.asarray(_ROAD_LIFT.get("top", ROAD_LIFT_TOP), float)
    lv = sc[None, :] + (top - sc)[None, :] * np.asarray(w, float)[:, None]
    return _gamma_read(np.rint(_gamma_inverse_np(np.clip(lv, 0.0, 1.0)) * 255.0) / 255.0)


def tunnel_pool_uv(pos, lamps):
    """The shell's lightmap uv of each vertex: its place on the ramp by the distance to the nearest lamp."""
    d = np.full(len(pos), 1e9)
    for i in range(0, len(pos), 2000):
        q = pos[i:i + 2000]
        d[i:i + 2000] = np.sqrt(((q[:, None, :] - lamps[None, :, :]) ** 2).sum(2)).min(1)
    u = np.exp(-(d / TUNNEL_POOL) ** 2)
    return np.c_[u * (1.0 - 1.0 / TUNNEL_LIGHT_LEVELS) + 0.5 / TUNNEL_LIGHT_LEVELS, np.full(len(pos), 0.5)]


def tunnel_wall_lamps(arc, meshes):
    """(m, 3) centres of FM1's tunnel lamps (each 20 vertices of its mesh), the mesh of each, and the mesh's first lamp's brightest and darkest
    faces' uv boxes in the texture: (lamps, mesh index per lamp, one mesh, bright box, dark box)."""
    out, who, one = [], [], None
    for m in meshes:
        if m.diffuse is None or m.length not in (24, 28) or not re.search(TUNNEL_LAMP_TEX, arc.entries[m.diffuse]["name"]):
            continue
        pos, _n, uv0, _l, tris, _s = mesh_arrays(m)
        pos = np.asarray(pos)
        if len(pos) % 20:
            raise SystemExit(f"{m.name}: {len(pos)} vertices, a tunnel lamp was 20")
        out.append(pos.reshape(-1, 20, 3).mean(1))
        who += [m.index] * (len(pos) // 20)
        if one is None and len(pos) == 20:
            fmt, w, h, lv = texture_chain(arc.data(m.diffuse))
            img = decode_dxt_np(lv[0], w, h, fmt)[..., :3].astype(float).mean(2)
            uv = _shift_uv(uv0)
            lum = []
            for t in tris:
                c = uv[list(t)].mean(0)
                lum.append(float(img[int(np.mod(c[1], 1.0) * h) % h, int(np.mod(c[0], 1.0) * w) % w]))
            box = lambda t: (*uv[list(t)].min(0), *uv[list(t)].max(0))
            one = (m, box(tris[int(np.argmax(lum))]), box(tris[int(np.argmin(lum))]))
    return (np.vstack(out), who, *one) if out else (None, [], None, None, None)


def tunnel_centre_lamps(ai_pts, roofed, roof, lamps):
    """[(centre, along)] of the centre row: each TUNNEL_CENTRE_STEP m along the roofed line, halfway between the wall lamps left and
    right of it, just under the roof. Where a side bay spreads the wall lamps past TUNNEL_CENTRE_GAP the row carries on straight past
    it: its offset from the line is interpolated from the stretches either side."""
    P = np.array([[p[0], p[2], -p[1]] for p in ai_pts])
    n = len(P)
    v0, e1, e2 = roof
    alongs = P[(np.arange(n) + 1) % n] - P[np.arange(n) - 1]
    alongs[:, 1] = 0.0
    alongs /= np.maximum(np.linalg.norm(alongs, axis=1, keepdims=True), 1e-9)
    sides = np.c_[alongs[:, 2], np.zeros(n), -alongs[:, 0]]
    offs = np.full(n, np.nan)
    for i in roofed:
        near = lamps[np.linalg.norm(lamps[:, [0, 2]] - P[i, [0, 2]], axis=1) < 13.0]
        off = (near - P[i]) @ sides[i]
        if (off > 0).any() and (off < 0).any() and off[off > 0].min() - off[off < 0].max() <= TUNNEL_CENTRE_GAP:
            offs[i] = (off[off > 0].min() + off[off < 0].max()) / 2
    good = np.nonzero(np.isfinite(offs))[0]
    offs = np.interp(np.arange(n), good, offs[good]) if len(good) else np.zeros(n)
    out, run = [], TUNNEL_CENTRE_STEP
    for i in range(n):
        step = np.linalg.norm(P[(i + 1) % n] - P[i])
        run += step
        if i not in roofed or run < TUNNEL_CENTRE_STEP:
            continue
        along = alongs[i]
        c = P[i] + sides[i] * offs[i]
        t = _ray_first(c[None] + [0.0, 1.0, 0.0], np.array([0.0, 1.0, 0.0]), v0, e1, e2)[0]
        if not np.isfinite(t) or t > 12.0:
            continue
        c[1] += 1.0 + t - 0.02
        out.append((c, along))
        run = 0.0
    return out


def tunnel_centre_piece(c, along, bright, dark, name):
    """One centre lamp: a box under the roof, its underside on the lamp's brightest face of the texture, its sides on the darkest."""
    side = np.array([along[2], 0.0, -along[0]])
    down = np.array([0.0, -1.0, 0.0])
    L, W, D = (s / 2 for s in TUNNEL_CENTRE_SIZE)
    D *= 2
    faces = [(down, along * L, side * W, c + down * D, bright),
             (along, side * W, -down * D / 2, c + along * L + down * D / 2, dark), (-along, side * W, -down * D / 2, c - along * L + down * D / 2, dark),
             (side, along * L, -down * D / 2, c + side * W + down * D / 2, dark), (-side, along * L, -down * D / 2, c - side * W + down * D / 2, dark)]
    pos, nrm, uv, tris = [], [], [], []
    for f, a, b, o, box in faces:
        k = len(pos)
        for sa, sb, u, v in ((-1, -1, box[0], box[1]), (1, -1, box[2], box[1]), (1, 1, box[2], box[3]), (-1, 1, box[0], box[3])):
            pos.append(o + a * sa + b * sb)
            nrm.append(f)
            uv.append((u, v))
        g = np.cross(pos[k + 1] - pos[k], pos[k + 2] - pos[k])
        tris += [(k, k + 1, k + 2), (k, k + 2, k + 3)] if g @ f >= 0 else [(k, k + 2, k + 1), (k, k + 3, k + 2)]
    p = Piece(name, np.array(pos), np.array(nrm), np.array(uv), None, tris, None)
    p.lm_ent = None
    return p


def roof_triangles(arc, meshes):
    """(v0, e1, e2) of FM1's tunnel roof (texture `tunnel_top`)."""
    tri = []
    for m in meshes:
        if m.diffuse is None or m.length not in (24, 28) or "tunnel_top" not in arc.entries[m.diffuse]["name"]:
            continue
        pos, _n, _u, _l, tris, _s = mesh_arrays(m)
        T = np.array(tris)
        tri.append((pos[T[:, 0]], pos[T[:, 1]] - pos[T[:, 0]], pos[T[:, 2]] - pos[T[:, 0]]))
    return tuple(np.concatenate([t[k] for t in tri]) for k in range(3)) if tri else None


def overhead_pieces(ai_pts, roofed):
    """[Piece] of flat strips along the roofed line, OVERHEAD_HALF m each side at the road's height, OVERHEAD_STEP m each, their lightmap u
    0 under the roof and fading to 1 over OVERHEAD_RAMP m at each end: what the cars' overhead view reads there."""
    P = np.array([[p[0], p[2], -p[1]] for p in ai_pts])
    n = len(P)
    runs, cur = [], []
    for i in range(n):
        if i in roofed:
            cur.append(i)
        elif cur:
            runs.append(cur)
            cur = []
    if cur:
        if runs and runs[0][0] == 0:
            runs[0] = cur + runs[0]
        else:
            runs.append(cur)
    out = []
    for r, run in enumerate(runs):
        pts = P[run]
        s = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(pts, axis=0), axis=1))]
        along = np.gradient(pts, axis=0)
        along[:, 1] = 0.0
        along /= np.maximum(np.linalg.norm(along, axis=1, keepdims=True), 1e-9)
        side = np.c_[along[:, 2], np.zeros(len(pts)), -along[:, 0]]
        fade = np.clip(1.0 - np.minimum(s, s[-1] - s) / OVERHEAD_RAMP, 0.0, 1.0)
        for a in range(0, int(s[-1] // OVERHEAD_STEP) + 1):
            ks = np.nonzero((s >= a * OVERHEAD_STEP) & (s <= (a + 1) * OVERHEAD_STEP + 3.0))[0]
            if len(ks) < 2:
                continue
            pos = np.vstack([np.c_[pts[ks] + side[ks] * q] for q in (-OVERHEAD_HALF, OVERHEAD_HALF)])
            pos[:, 1] -= 0.02
            lm = np.c_[np.r_[fade[ks], fade[ks]] * (1.0 - 1.0 / TUNNEL_LIGHT_LEVELS) + 0.5 / TUNNEL_LIGHT_LEVELS, np.full(2 * len(ks), 0.5)]
            m = len(ks)
            tris = []
            for j in range(m - 1):
                tris += [(j, j + 1, m + j + 1), (j, m + j + 1, m + j)]
            up = np.tile([0.0, 1.0, 0.0], (2 * m, 1))
            tris = [t if np.cross(pos[t[1]] - pos[t[0]], pos[t[2]] - pos[t[0]])[1] >= 0 else (t[0], t[2], t[1]) for t in tris]
            # (uv0 only so the tangent frame has an area to work from; pass 0 reads the lightmap)
            p = Piece(f"overhead_{r}_{a}", pos, up, (pos[:, [0, 2]] - pos[:, [0, 2]].min(0)) / 100.0, lm, tris, None)
            p.lm_ent = None
            p.src = -1
            out.append(p)
    return out


def tree_sheet_levels(fmt, w, h, levels):
    """A leaf sheet's levels with every level's alpha on or off and as much of each level on as of the top one: FM4's
    two-sided effects draw through alpha to mask, where a fraction shows as a dotted pattern, and FM1's averaged
    levels thin out to nothing (11 % of the sheet at the top level, 0 by the seventh). Colours of the opaque texels only."""
    hf = _hf()
    img = decode_dxt_np(levels[0], w, h, fmt).astype(np.float64)
    on = (img[..., 3] >= 128).astype(np.float64)
    cover = float(on.mean())
    img[..., 3] = on * 255
    out = [img]
    col, wt = img[..., :3] * on[..., None], on
    plain = img[..., :3]

    def half(a):
        if a.shape[0] > 1:
            a = 0.5 * (a[0::2] + a[1::2])
        if a.shape[1] > 1:
            a = 0.5 * (a[:, 0::2] + a[:, 1::2])
        return a
    for _ in levels[1:]:
        col, wt, plain = half(col), half(wt), half(plain)
        cut = float(np.quantile(wt, 1.0 - cover))
        lv = np.zeros(wt.shape + (4,))
        lv[..., :3] = np.where(wt[..., None] > 0, col / np.maximum(wt[..., None], 1e-9), plain)
        lv[..., 3] = np.where(wt > cut, 255.0, 0.0)
        out.append(lv)
    return [hf.encode_level(20, lv) if fmt == "DXT5" else encode_dxt1a(lv) for lv in out]


def tree_pieces(arc, m, ai_xy, ai_acc, sun):
    """FM1's tree record `m` as a Piece in FM4's frame (TREE_FACE_BACK ...): the crown at its instance, uv as FM1's shader
    has it, the lightmap uv on the TREE_LIGHT ramp."""
    vb, s, idx = m.blocks()
    n = len(vb) // s
    raw = np.frombuffer(vb, np.uint8).reshape(n, s)
    f = raw.copy().view("<f4").reshape(n, s // 4).astype(np.float64)
    M, t, sc = (np.array(x, np.float64) for x in f1.tree_instance(arc, m))
    uv = fm1_uv(raw[:, 16:20].copy().view("<i2").reshape(n, 2))
    off = f[:, 9:11] * TREE_CARD_SCALE_FM1 * sc[:2]
    frame = np.array([1.0, 1.0, -1.0])                # FM1 mesh frame -> FM4 render frame
    centre = (f[:, 0:3] @ M + t) * frame
    heart = (f[0, 5:8] @ M + t) * frame               # the crown's middle (FM1 lights its cards round it)
    rad = max(np.linalg.norm(centre - heart, axis=1).max(), 1e-6)
    rng = np.random.default_rng(zlib.crc32(m.name.encode()))
    pos, nrm, light = np.zeros((n, 3)), np.zeros((n, 3)), np.zeros(n)
    cards = {}
    for v in range(n):
        cards.setdefault(tuple(f[v, 0:3]), []).append(v)
    for vs in cards.values():
        c = centre[vs[0]]
        yaw, tilt, jit = rng.uniform(-TREE_YAW, TREE_YAW), rng.uniform(-TREE_TILT, TREE_TILT), rng.uniform(-0.06, 0.06)
        q = np.array([c[0], -c[2]])
        k = int(((ai_xy - q) ** 2).sum(1).argmin())
        d = ai_xy[int(np.searchsorted(ai_acc, (ai_acc[k] - TREE_FACE_BACK) % ai_acc[-1])) % len(ai_xy)] - q
        fwd = np.array([d[0], 0.0, -d[1]]) / max(np.linalg.norm(d), 1e-6)     # towards the line, FM4 frame
        ca, sa = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
        fwd = np.array([fwd[0] * ca - fwd[2] * sa, 0.0, fwd[0] * sa + fwd[2] * ca])
        right = np.cross([0.0, 1.0, 0.0], fwd)
        up = np.array([0.0, math.cos(math.radians(tilt)), 0.0]) + fwd * math.sin(math.radians(tilt))
        out = (c - heart) / rad
        o = out + [0.0, 0.35, 0.0]
        o = o / max(np.linalg.norm(o), 1e-6)
        lit = TREE_SHADE + (TREE_LIT - TREE_SHADE) * (0.7 * (0.5 + 0.5 * float(o @ sun)) + 0.3 * (0.5 + 0.5 * o[1]))
        lit *= TREE_INNER + (1.0 - TREE_INNER) * min(float(np.linalg.norm(out)), 1.0)
        hy = max(np.abs(off[vs, 1]).max(), 1e-6)
        for v in vs:
            pos[v] = c + right * off[v, 0] + up * off[v, 1]
            nrm[v] = -fwd
            light[v] = lit * (1.0 + jit + 0.10 * off[v, 1] / hy)
    tris = []
    seen = set()
    for a, b, c in m.triangles(idx):
        key = tuple(sorted((a, b, c)))
        if key in seen:
            continue
        seen.add(key)
        g = np.cross(pos[b] - pos[a], pos[c] - pos[a])
        tris.append((a, b, c) if g @ nrm[a] >= 0 else (a, c, b))
    lm = np.c_[np.clip(light, 0.0, 1.0) * (1.0 - 1.0 / TREE_LIGHT_LEVELS) + 0.5 / TREE_LIGHT_LEVELS, np.full(n, 0.5)]
    p = Piece(m.name, pos, nrm, uv, lm, tris, None)
    p.src = m.index
    return p


# FM4's own crowd (crowd_people / crowd_file) in place of FM1's people (the crowds floated about
# 1.5 m and looked stretched). A card's stored point is its centre, 0.95 m up, which card_pieces
# took for the feet. FM1's ambient cards (class 21) become FM4 standing people on the surface under them, its
# grandstand spectators (texture `person1segment`, quads of body parts) FM4 seated people, one per CROWD_SPACING m,
# on the surface under each; all face the AI line. FM4's .crowd (version 2, big-endian):
# u32 version, u32 groups, u32 people; per group float3 end A, end B, centre C, float radius, u32 0, u32 first person,
# u32 count (52 bytes); per person u8 kind (0 seated, 1 standing, 2-5 rarer), u8 figure 0-14, u8 c, u8 0, u32 0,
# half dx, dy, dz from C (the point the person stands or sits on) and half yaw, facing (sin, -cos) in FM4's frame.
CROWD_FM4 = True
CROWD_STAND_TEX = "person1segment"
CROWD_SPACING = 1.0               # FM4 draws at most 200 people a frame (exactly 200 drawn in the player's race
# view with 370 within 60 m, the rest came and went); 2 m keeps that view under 200
# big groups: FM4 drew at most 200 crowd draws in the player's race view (exactly 200 with 209 small groups; people
# came and went); FM4's own groups hold up to 815 people within about 40 m
CROWD_GROUP_N, CROWD_GROUP_R = 600, 45.0
CROWD_NEAR_MAX, CROWD_NEAR_R = 170, 60.0       # under FM4's 200 a frame (crowd_split, crowd_file)
CROWD_SEATED, CROWD_STANDING = 0, 1
CROWD_CARD_HALF = 0.95              # a card's centre over its feet when no surface is found under it
CROWD_BOX_PAD = 0.01                # a group's A..B box this much wider than its people (crowd_file)


def _ground_below(points, S, start=0.05, reach=4.0):
    """Distance down from each point (FM4 frame) to the first scene surface, from `start` m above it; inf if none."""
    if not len(points):
        return np.zeros(0)
    lo_b = points.min(0) - [1.0, reach + 1.0, 1.0]
    hi_b = points.max(0) + [1.0, start + 1.0, 1.0]
    near = np.all((S["hi"] >= lo_b) & (S["lo"] <= hi_b), axis=1)
    v0, e1, e2 = S["V0"][near], S["E1"][near], S["E2"][near]
    down = np.array([0.0, -1.0, 0.0])
    out = np.full(len(points), np.inf)
    cell = {}
    for i, p in enumerate(points):
        cell.setdefault((int(p[0] // 20), int(p[2] // 20)), []).append(i)
    for (cx, cz), ids in cell.items():
        sel = ((v0[:, 0] + np.minimum(0, np.minimum(e1[:, 0], e2[:, 0])) <= cx * 20 + 21)
               & (v0[:, 0] + np.maximum(0, np.maximum(e1[:, 0], e2[:, 0])) >= cx * 20 - 1)
               & (v0[:, 2] + np.minimum(0, np.minimum(e1[:, 2], e2[:, 2])) <= cz * 20 + 21)
               & (v0[:, 2] + np.maximum(0, np.maximum(e1[:, 2], e2[:, 2])) >= cz * 20 - 1))
        o = points[ids] + [0.0, start, 0.0]
        t = _ray_first(o, down, v0[sel], e1[sel], e2[sel]) - start
        out[ids] = np.where(t <= reach, t, np.inf)
    return out


CROWD_ROAD_TEX = r"road|curb|rumble|line|kerb"      # what a person may not stand on (crowd_people)


def _on_surface(points, S, tex_re):
    """For each point (FM4 frame): is the first surface under it (within 1 m) a road (class 10 / 11) or one whose
    texture name matches `tex_re`?"""
    out = np.zeros(len(points), bool)
    down = np.array([0.0, -1.0, 0.0])
    for i0 in range(0, len(points), 64):
        P = points[i0:i0 + 64]
        lo_b, hi_b = P.min(0) - [1, 2, 1], P.max(0) + [1, 1, 1]
        sel = np.nonzero(np.all((S["hi"] >= lo_b) & (S["lo"] <= hi_b), axis=1))[0]
        if not len(sel):
            continue
        # from 1 m up: the ray test ignores the first 0.3 m, and a person stands right on the surface (from 0.3 m up
        # the road under the people was never seen: 110 stood on it)
        d, j = _ray_hit(P + [0.0, 1.0, 0.0], down, S["V0"][sel], S["E1"][sel], S["E2"][sel])
        for k, (dd, jj) in enumerate(zip(d, j)):
            if jj < 0 or dd > 2.0:
                continue
            cls, name = S["meta"][S["idx"][sel[jj]]]
            out[i0 + k] = cls in (10, 11) or bool(re.search(tex_re, name.split("__")[-1].lower()))
    return out


def crowd_people(arc, meshes, S):
    """[(point FM4 frame, kind)]: FM4 standing people for FM1's ambient cards and seated people for its grandstand
    spectators, on the surface under them (crowd note above)."""
    people = []
    cards = []
    for m in meshes:
        if m.length == 32 and (m.material & 0xFF) == 21:
            vb, s, idx = m.blocks()
            n = len(vb) // s
            f = np.frombuffer(vb, np.uint8).reshape(n, s).copy().view("<f4").reshape(n, s // 4).astype(np.float64)
            cards.append(f[::4, 0:3] * [1.0, 1.0, -1.0])
    if cards:
        c = np.concatenate(cards)
        t = _ground_below(c, S, start=0.05, reach=3.0)
        foot = c - np.c_[np.zeros(len(c)), np.where(np.isfinite(t), t, CROWD_CARD_HALF), np.zeros(len(c))]
        # none on the track: FM1 has a few cards over its road and kerbs (people "in the middle of the road" in FM4's
        # crowd, the player's race): a person whose ground is a road, a road line or a kerb is left out
        on_road = _on_surface(foot, S, CROWD_ROAD_TEX)
        people += [(p, CROWD_STANDING) for p, r in zip(foot, on_road) if not r]
    for m in meshes:
        if m.diffuse is None or CROWD_STAND_TEX not in arc.entries[m.diffuse]["name"] or m.length not in (24, 28):
            continue
        pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        T = np.array(tris)
        ctr = pos[T].mean(1)
        # one person per CROWD_SPACING (level distance) among the quads' centres, at its highest quad (the head)
        grid = {}
        picks = []
        for p in ctr[np.argsort(-ctr[:, 1])]:
            key = (int(p[0] // CROWD_SPACING), int(p[2] // CROWD_SPACING))
            if any(np.hypot(*(q[[0, 2]] - p[[0, 2]])) < CROWD_SPACING and abs(q[1] - p[1]) < 1.2
                   for dx in (-1, 0, 1) for dz in (-1, 0, 1) for q in grid.get((key[0] + dx, key[1] + dz), ())):
                continue
            grid.setdefault(key, []).append(p)
            picks.append(p)
        picks = np.array(picks)
        t = _ground_below(picks, S, start=0.0, reach=2.0)
        ok = np.isfinite(t)
        people += [(p - [0.0, d, 0.0], CROWD_SEATED, m.index) for p, d in zip(picks[ok], t[ok])]
    return people


def crowd_split(people, ai_xy):
    """(3D people [(point, kind)], FM1 stand meshes left as flat far crowds): FM4 draws at most 200 crowd people a
    frame, the nearest first, so the 3D crowd keeps at most CROWD_NEAR_MAX people
    within CROWD_NEAR_R m of every point of the line. Whole stands first, nearest
    the line first, then the pavement people one by one; a stand that does not fit
    stays FM1's flat spectator mesh, race-only (each stand wholly one or the other)."""
    kept, far = [], set()
    if not people:
        return kept, far
    pts = ai_xy[::3]
    count = np.zeros(len(pts), int)

    def near(P):
        q = np.c_[P[:, 0], -P[:, 2]]
        return (np.hypot(q[:, None, 0] - pts[None, :, 0], q[:, None, 1] - pts[None, :, 1]) < CROWD_NEAR_R)

    stand = [p for p in people if len(p) < 3 or p[2] is None]
    seats = collections.defaultdict(list)
    for p in people:
        if len(p) >= 3 and p[2] is not None:
            seats[p[2]].append(p)
    order = sorted(seats, key=lambda s: np.min(np.hypot(*(np.c_[[q[0][0] for q in seats[s]], [-q[0][2] for q in seats[s]]][:, None, :] - pts[None]).transpose(2, 0, 1)), axis=None))
    for s in order:
        P = np.array([q[0] for q in seats[s]])
        add = near(P).sum(0)
        if not CROWD_NEAR_MAX or ((count + add) <= CROWD_NEAR_MAX).all():
            count += add
            kept += [(q[0], q[1]) for q in seats[s]]
        else:
            far.add(s)
    # then the pavement people, one by one, where the budget is left
    if stand:
        Ns = near(np.array([p[0] for p in stand]))
        for p, n in zip(stand, Ns):
            if not CROWD_NEAR_MAX or (count[n] < CROWD_NEAR_MAX).all():
                count += n
                kept.append((p[0], p[1]))
    return kept, far


def crowd_file(people, ai_xy, donor_crowd, rep, seed=188):
    """FM4's .crowd (version 2) of `people` [(point, kind)]: groups of up to CROWD_GROUP_N people within
    CROWD_GROUP_R of their first along the line, each person facing the line, its figure and `c` byte drawn from the
    donor's people of the same kind."""
    if not people:
        return struct.pack(">3I", 2, 0, 0)
    d = donor_crowd
    ng, npp = struct.unpack_from(">2I", d, 4)
    recs = np.frombuffer(d, np.uint8, count=16 * npp, offset=12 + 52 * ng).reshape(npp, 16)
    pool = {k: recs[recs[:, 0] == k][:, 1:3] for k in (CROWD_SEATED, CROWD_STANDING)}
    rng = np.random.default_rng(seed)
    P = np.array([p for p, k in people])
    K = np.array([k for p, k in people])
    # FM4 draws at most a fixed number of crowd people a frame, the nearest in front of the camera first, and none
    # beyond (200 in the player's 12-car race: / 70899; the rest came and went at the cut). Thin the
    # crowd so that no point of the line has more than CROWD_NEAR_MAX people within CROWD_NEAR_R m, evenly.
    keep = np.ones(len(P), bool)
    q_all = np.c_[P[:, 0], -P[:, 2]]
    for k in range(0, len(ai_xy), 3):
        near = np.nonzero(keep & (np.hypot(*(q_all - ai_xy[k]).T) < CROWD_NEAR_R))[0]
        if CROWD_NEAR_MAX and len(near) > CROWD_NEAR_MAX:
            keep[rng.choice(near, len(near) - CROWD_NEAR_MAX, replace=False)] = False
    thinned = int((~keep).sum())
    P, K = P[keep], K[keep]
    q = np.c_[P[:, 0], -P[:, 2]]                       # AI frame
    near = np.array([int(((ai_xy - x) ** 2).sum(1).argmin()) for x in q])
    order = np.lexsort((near, K))
    groups, cur = [], []
    for i in order:
        if cur and (len(cur) >= CROWD_GROUP_N or K[i] != K[cur[0]]
                    or np.linalg.norm(P[i] - P[cur[0]]) > CROWD_GROUP_R):
            groups.append(cur)
            cur = []
        cur.append(i)
    groups.append(cur)
    head = bytearray(struct.pack(">3I", 2, len(groups), len(P)))
    body = bytearray()
    first = 0
    for g in groups:
        pts = P[g]
        # A / B = the group's box (per-axis min / max of its people), as in every FM4 .crowd (crowd46e: 19 tracks, all
        # but a few groups exact): FM4 draws a person beyond SpriteDistance as a sprite at A + (B - A) * f, f a 10-bit
        # fraction per axis that wraps outside 0..1 (the sprite vertex buffer of F10 43466). With A /
        # B two people at the ends of the long axis (until out45) sprites landed up to 45 m off: on the road, the Sparco
        # bridge, and away from where the 3D person stood at 60 m (the pop at the edge). The box is taken around the
        # stored (half-float) positions and 1 cm wider, so no fraction falls outside 0..1 and wraps
        C = (pts.min(0) + pts.max(0)) / 2
        stored = C + (pts - C).astype(">f2").astype(np.float64)
        h = np.abs(stored - C).max(0) + CROWD_BOX_PAD
        A, B = C - h, C + h
        r = float(np.linalg.norm(pts - C, axis=1).max())
        head += struct.pack(">10f3I", *A, *B, *C, r, 0, first, len(g))
        for i in g:
            to = ai_xy[near[i]] - q[i]
            fx, fz = to[0], -to[1]                    # FM4 frame
            yaw = math.atan2(fx, -fz)
            if yaw < -math.pi / 2:
                yaw += 2 * math.pi
            fig, c = pool[K[i]][rng.integers(len(pool[K[i]]))] if len(pool[K[i]]) else (rng.integers(15), 255)
            body += struct.pack(">BBBBI", int(K[i]), int(fig), int(c), 0, 0)
            body += np.array([*(P[i] - C), yaw], ">f2").tobytes()
        first += len(g)
    kinds = Counter(int(k) for k in K)
    log(rep, f"crowd: FM4's own people in place of FM1's cards and spectators: {kinds.get(CROWD_STANDING, 0)} standing "
             f"(FM1's ambient cards), {kinds.get(CROWD_SEATED, 0)} seated (FM1's grandstands), {len(groups)} groups; "
             f"figures as the donor's; {thinned} left out to keep at most {CROWD_NEAR_MAX} within {CROWD_NEAR_R:g} m "
             f"of any point of the line")
    return bytes(head + body)


# A ground plane under the whole track (ground_pieces): FM1 models nothing beside its open-sided tunnel at road level
# nor under some gaps between blocks; FM4's chase camera has no world collision, so after a wall hit it ends up
# beyond the wall and showed the empty grey clear colour there
GROUND_TEX = "terr_dirt"
GROUND_BELOW, GROUND_MARGIN, GROUND_UV_M = 0.3, 200.0, 8.0


def ground_pieces(arc, meshes, ai_xy):
    """[(tile, Piece)]: one quad per 300 m tile over the track's extent plus a margin, GROUND_BELOW under the lowest
    road point, FM1's dirt texture tiled every GROUND_UV_M metres, facing up (FM4 frame)."""
    ent = next((m.diffuse for m in meshes if m.diffuse is not None
                and arc.entries[m.diffuse]["name"].endswith(GROUND_TEX)), None)
    if ent is None:
        return []
    ys = [np.array(m.positions())[:, 1].min() for m in meshes
          if (m.material & 0xFF) == 10 and m.length in (24, 28)]
    y = min(ys) - GROUND_BELOW
    x0, z0 = ai_xy.min(0) - GROUND_MARGIN            # AI frame (x, AI y); FM4 render z = -AI y
    x1, z1 = ai_xy.max(0) + GROUND_MARGIN
    out = []
    for tx in range(int(x0 // TILE), int(x1 // TILE) + 1):
        for tz in range(int(-z1 // TILE), int(-z0 // TILE) + 1):
            ax, bx = max(tx * TILE, x0), min((tx + 1) * TILE, x1)
            az, bz = max(tz * TILE, -z1), min((tz + 1) * TILE, -z0)
            if bx <= ax or bz <= az:
                continue
            pos = np.array([[ax, y, az], [bx, y, az], [bx, y, bz], [ax, y, bz]], float)
            nrm = np.tile([0.0, 1.0, 0.0], (4, 1))
            uv = np.ascontiguousarray(_shift_uv(pos[:, [0, 2]] / GROUND_UV_M))
            # facing up in FM4's frame (the winding the converted roads have)
            tris = [(0, 2, 1), (0, 3, 2)]
            g = np.cross(pos[2] - pos[0], pos[1] - pos[0])
            if g[1] < 0:
                tris = [(0, 1, 2), (0, 2, 3)]
            p = Piece("ground_fill", pos, nrm, uv, None, tris, None)
            p.diffuse_ent = ent
            p.lm_ent = None
            out.append(((tx, tz), p))
    return out


# A second fill just under the street (street_fill): FM1 leaves thin slits between kerbs,
# walls and pavements (and open patches between blocks) through which the camera saw the
# ground plane metres below, at the tunnel's level. 10 m cells within STREET_FILL_NEAR of
# a road, STREET_FILL_BELOW under the lowest road near them, only where no FM1 surface in
# the cell lies lower (subway stairs, the tunnel and its approaches keep their depth).
STREET_FILL_CELL, STREET_FILL_NEAR, STREET_FILL_BELOW = 10.0, 25.0, 0.35


def street_fill(S, ent):
    """[(tile, Piece)]: the street-level fill (above), FM4 frame, FM1's dirt texture `ent`."""
    cls = np.array([S["meta"][i][0] for i in S["idx"]])
    pts = np.concatenate([S["V0"], S["V0"] + S["E1"], S["V0"] + S["E2"]])
    pcls = np.concatenate([cls, cls, cls])
    C = STREET_FILL_CELL
    ix, iz = np.floor(pts[:, 0] / C).astype(int), np.floor(pts[:, 2] / C).astype(int)
    road = pcls == 10
    rmin, amin = {}, {}
    for a, b, y, r in zip(ix, iz, pts[:, 1], road):
        k = (int(a), int(b))
        if y < amin.get(k, np.inf):
            amin[k] = y
        if r and y < rmin.get(k, np.inf):
            rmin[k] = y
    rad = int(math.ceil(STREET_FILL_NEAR / C))
    cells = {}
    for (a, b), y in rmin.items():
        for da in range(-rad, rad + 1):
            for db in range(-rad, rad + 1):
                k = (a + da, b + db)
                cells[k] = min(cells.get(k, np.inf), y)
    by_tile = collections.defaultdict(list)
    floor = min(rmin.values()) if rmin else 0.0       # the ground plane's road level (ground_pieces)
    for (a, b), y in cells.items():
        y = y - STREET_FILL_BELOW
        if amin.get((a, b), np.inf) < y - 0.01 or y < floor + 1.0:
            continue                    # something lower to keep, or the ground plane is there already
        x0, z0 = a * C, b * C
        by_tile[(int(x0 // TILE), int(z0 // TILE))].append(
            np.array([[x0, y, z0], [x0 + C, y, z0], [x0 + C, y, z0 + C], [x0, y, z0 + C]], float))
    out = []
    for tile, quads in by_tile.items():
        pos = np.concatenate(quads)
        nrm = np.tile([0.0, 1.0, 0.0], (len(pos), 1))
        uv = np.ascontiguousarray(_shift_uv(pos[:, [0, 2]] / GROUND_UV_M))
        g = np.cross(pos[2] - pos[0], pos[1] - pos[0])
        t0 = [(0, 2, 1), (0, 3, 2)] if g[1] >= 0 else [(0, 1, 2), (0, 2, 3)]
        tris = [(4 * q + a, 4 * q + b, 4 * q + c) for q in range(len(quads)) for a, b, c in t0]
        p = Piece("street_fill", pos, nrm, uv, None, tris, None)
        p.diffuse_ent = ent
        p.lm_ent = None
        out.append((tile, p))
    return out


# A panel behind a guardrail that stands at a drop (rail_backing): FM1's
# corrugated rails are beams with gaps between them, and where the ground
# behind falls away (to the road below, the tunnel's approach) the gaps showed
# that road. Behind each such stretch: a concrete panel RAIL_BACK m behind the
# rail, from its top down to the first surface under the rail's foot.
RAIL_TEX = r"barr_guardrail_00[13]"
RAIL_BACK, RAIL_DROP = 0.15, 1.0
RAIL_RGB = (96, 96, 92)
RAIL_KEY = ("solid",) + RAIL_RGB


def rail_backing(pos, nrm, tris, S, mesh_index, ai_xy):
    """(positions, normals, triangles) of the panel behind a guardrail mesh where the ground behind it drops away
    (above), or None. FM4 frame; both faces."""
    dxz = np.linalg.norm(pos[:, None, [0, 2]] - pos[None, :, [0, 2]], axis=2)
    near = dxz < 0.4
    ylo = np.where(near, pos[None, :, 1], np.inf).min(1)
    yhi = np.where(near, pos[None, :, 1], -np.inf).max(1)
    hv = nrm * np.array([1.0, 0.0, 1.0])
    hv /= np.maximum(np.linalg.norm(hv, axis=1, keepdims=True), 1e-6)
    lo_b, hi_b = pos.min(0) - 3.0, pos.max(0) + 3.0
    lo_b[1] -= 20.0
    sel = np.all((S["hi"] >= lo_b) & (S["lo"] <= hi_b), axis=1) & (S["idx"] != mesh_index)
    v0, e1, e2 = S["V0"][sel], S["E1"][sel], S["E2"][sel]
    down = np.array([0.0, -1.0, 0.0])
    bottom = pos[:, 1] <= ylo + 0.03
    P, T = [], []
    done = set()
    for a, b, c in tris:
        for u, w in ((a, b), (b, c), (c, a)):
            if not (bottom[u] and bottom[w]) or (min(u, w), max(u, w)) in done:
                continue
            done.add((min(u, w), max(u, w)))
            if np.hypot(*(pos[u] - pos[w])[[0, 2]]) < 0.05:
                continue
            mid = (pos[u] + pos[w]) / 2
            # towards the track: from the edge to the nearest point of the AI line (FM1's rail normals face either way)
            q_ = np.array([mid[0], -mid[2]])
            kk = int(((ai_xy - q_) ** 2).sum(1).argmin())
            h = np.array([ai_xy[kk][0] - q_[0], 0.0, -(ai_xy[kk][1] - q_[1])])
            if np.linalg.norm(h) < 1e-6:
                continue
            h /= np.linalg.norm(h)
            behind = mid - h * 1.0 + [0.0, 0.02, 0.0]
            # from 2 cm down (the 0.3 m start of _ray_first missed ground right under the rail's foot, and the start
            # straight's wall got a flat panel over its whole length: the beige wall of F10 41721)
            if _ray_first(behind[None], down, v0, e1, e2, tmin=0.02)[0] < RAIL_DROP:
                continue                # ground right behind the rail: nothing to hide
            if not _ray_first((mid + h * 1.0 + [0.0, 0.02, 0.0])[None], down, v0, e1, e2, tmin=0.02)[0] < RAIL_DROP:
                continue                # no road on the near side either: not a rail at a drop seen from the road
            quad = []
            for q in (pos[u], pos[w]):
                foot = _ray_first(q[None] + [0.0, 0.02, 0.0], down, v0, e1, e2, tmin=0.02)[0]
                yb = q[1] + 0.02 - (foot if foot < 1.5 else 0.3)
                top = max(yhi[u], yhi[w])
                quad.append((q - h * RAIL_BACK) * [1, 0, 1] + [0, yb, 0])
                quad.append((q - h * RAIL_BACK) * [1, 0, 1] + [0, top, 0])
            k = len(P)
            P.extend(quad)
            T += [(k, k + 2, k + 1), (k + 1, k + 2, k + 3)]
    if not T:
        return None
    P = np.array(P)
    n0 = len(P)
    P2 = np.concatenate([P, P])
    T2 = T + [(x + n0, z + n0, y + n0) for x, y, z in T]
    N2 = np.zeros_like(P2)
    for t in T2:
        g = np.cross(P2[t[1]] - P2[t[0]], P2[t[2]] - P2[t[0]])
        N2[list(t)] = g / max(np.linalg.norm(g), 1e-9)
    return P2, N2, T2


def tree_groups(arc, crowns, groups, ai_xy, sun, rep):
    """Each tree crown (tree_pieces) into its tile's group, or the nearest tile's holding the same sheet: no group is
    left empty, and none is added while a group holds the sheet, so the objects' order and numbers stay (a sheet no
    group holds starts new groups, after the others). `crowns`: (mesh, the group holding its place)."""
    acc = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(ai_xy, axis=0), axis=1))]
    sun = np.array(sun, np.float64)
    places = [k for k in groups if k[2] == TREE_LIGHT]
    where = {}
    pieces = {}
    for i, (m, place) in enumerate(crowns):
        p = tree_pieces(arc, m, ai_xy, acc, sun)
        pieces[i] = p
        c = p.pos.mean(0)
        tile = (int(c[0] // TILE), int(c[2] // TILE))
        key = ("alpha", m.diffuse, TREE_LIGHT, tile)
        if key not in groups:
            same = [k for k in places if k[1] == m.diffuse]
            if same:
                key = min(same, key=lambda k: (k[3][0] - tile[0]) ** 2 + (k[3][1] - tile[1]) ** 2)
            # (a crown whose sheet has no group yet - its tree has no trunk mesh the trunk-top placement could put it
            # by - takes a new group of its own tile)
        where[i] = key
    held = set(where.values())
    for i, (m, place) in enumerate(crowns):
        if place is not None and place not in held:
            where[i] = place
            held.add(place)
    for i, key in where.items():
        groups.setdefault(key, []).append(pieces[i])
    moved = sum(1 for i, (m, place) in enumerate(crowns) if place is not None and where[i] != place)
    log(rep, f"tree crowns at FM1's instances: {len(crowns)}, {sum(len(p.tris) for p in pieces.values()):,} triangles, "
             f"{sum(1 for m, place in crowns if place is None)} that the trunk-top placement left out; {moved} in another "
             f"tile's object than their old trunk top's")


def scene_groups(arc, meshes, ai_xy, rep, proof=None, tri_scene=None, tree_sun=None):
    """{group key: [Piece]} with key (template, diffuse entry, lightmap entry or 'white' / 'grey', tile or None),
    and the count of what was left out, by reason. `tree_sun`: the unit vector towards the sun, for cfg
    "tree_instances" (tree_pieces); else each crown on its trunk's top (card_pieces)."""
    groups = collections.OrderedDict()
    tree_crowns = []                    # (mesh, the group that holds the crown's place in the order, or None)
    skipped = Counter()
    by_name = collections.defaultdict(list)
    for m in meshes:
        by_name[m.name].append(m)
    # FM1's few LOD pairs (same name and diffuse, same box): the detailed one only, and only where
    # it covers the other (LOD_COVER of its area within 5 cm): most such "pairs" are sets of posts, bus-stop parts,
    # signs and lamp parts in different places, which the box test alone left out (84 meshes, 412 m2)
    lod_drop = set()
    for name, ms in by_name.items():
        if len(ms) < 2:
            continue
        for i, a in enumerate(ms):
            for b in ms[i + 1:]:
                if a.diffuse != b.diffuse or a.length != b.length or a.length >= 32:
                    continue
                pa, pb = np.array(a.positions()), np.array(b.positions())
                if np.abs(pa.min(0) - pb.min(0)).max() < 1.0 and np.abs(pa.max(0) - pb.max(0)).max() < 1.0:
                    drop, keep = (b, a) if a.nidx >= b.nidx else (a, b)
                    if covered_share(drop, keep) >= LOD_COVER:
                        lod_drop.add(drop.index)
    tops = {}
    for name, ms in by_name.items():
        P = np.concatenate([np.array(x.positions()) for x in ms if x.length not in (32, 44)] or [np.zeros((0, 3))])
        if len(P):
            tops[name] = np.array([(P[:, 0].min() + P[:, 0].max()) / 2, P[:, 1].max(), (P[:, 2].min() + P[:, 2].max()) / 2])

    cur = [-1]                          # the FM1 mesh being converted (a piece's `src`)
    pooled = [0]
    lamp_tris = [0]

    name_of = {m.index: m.name for m in meshes}
    mesh_of = {m.index: m for m in meshes}
    # cfg "road_bake": the line's points of the baked section, in FM4's frame (x, height ignored, z mirrored)
    bake_pts = None
    if _ROAD_BAKE and _ROAD_SHADOWS and ai_xy is not None and proof is None:
        ai = np.asarray(ai_xy, float)
        s_at = np.concatenate([[0.0], np.cumsum(np.hypot(*np.diff(ai, axis=0).T))])
        sel = (s_at >= float(_ROAD_BAKE["from"])) & (s_at <= float(_ROAD_BAKE["to"]))
        bake_pts = np.c_[ai[sel, 0], -ai[sel, 1]]

    def add(key, piece):
        if not hasattr(piece, "src"):
            piece.src = cur[0]
        if piece.src >= 0 and building_key(name_of[piece.src]) in LANDMARK_WHOLE:
            key = key[:3] + (("whole", building_key(name_of[piece.src])),)     # objects of its own (build_pvs)
        groups.setdefault(key, []).append(piece)
    nudges, tri_moves, tri_drops, (left_exact, n_close, layer_stats) = _memo(
        "layer_fixes", [layer_fixes], lambda: layer_fixes(arc, meshes)) if proof is None else layer_fixes(arc, meshes)
    if tri_scene is None and proof is None:
        tri_scene = scene_triangles(arc, meshes)
    if proof is None:
        def _backing():
            r = backing_depths(tri_scene)
            return r, backing_depths.dense, backing_depths.deep
        _progress(0.33, "the scene")
        backing, backing_depths.dense, backing_depths.deep = _memo("backing_depths", [backing_depths,
                                                                                      scene_triangles], _backing)
    else:
        backing = {}
    layered, two_sided, backed, shelled, interiors, railback, capped, deep_backed, end_walls, room_fills = (
        [0] for _ in range(10))
    for n_mesh, m in enumerate(meshes):
        if n_mesh % 256 == 0:
            _progress(0.38 + 0.09 * n_mesh / max(len(meshes), 1), "the scene")
        if proof is not None and m.index not in proof:
            continue
        cur[0] = m.index
        if m.index in lod_drop:
            skipped["the lower level of FM1's LOD pairs"] += 1
            continue
        cls = m.material & 0xFF
        if m.length == 32 and cls == 21:
            if CROWD_FM4 and proof is None:
                skipped["crowd cards (FM4's own crowd instead)"] += 1
                continue
            p = card_pieces(m, "crowd", ai_xy)
            c = p.pos.mean(0)
            add(("alpha", m.diffuse, "grey", (int(c[0] // TILE), int(c[2] // TILE))), p)
            continue
        if m.length == 44:
            key = next((re.sub(pat, r, m.name) for pat, r in TREE_TRUNK if re.match(pat, m.name)), None)
            if tree_sun is not None and proof is None:
                # (the same groups in the same order as crowns on trunk tops gave, so every other object keeps its
                # number and bytes: the tile of the top holds the place, tree_groups fills it)
                place = None
                if key in tops:
                    A_ = np.array(m.positions()).mean(0)
                    B_ = np.array(struct.unpack_from("<3f", m.blocks()[0], 20))
                    c_ = (tops[key] + (A_ - B_) * TREE_OFFSET_SCALE) * [1.0, 1.0, -1.0]
                    place = ("alpha", m.diffuse, TREE_LIGHT, (int(c_[0] // TILE), int(c_[2] // TILE)))
                    groups.setdefault(place, [])
                tree_crowns.append((m, place))
                continue
            if key is None or key not in tops:
                skipped["tree crowns without a trunk to sit on"] += 1
                continue
            p = card_pieces(m, "tree", ai_xy, tops[key])
            c = p.pos.mean(0)
            add(("alpha", m.diffuse, "grey", (int(c[0] // TILE), int(c[2] // TILE))), p)
            continue
        why = skip_reason(arc, m)
        if why:
            skipped[why] += 1
            continue
        try:
            pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        except ValueError as e:
            skipped[str(e)] += 1
            continue
        if not tris:
            skipped["no triangles"] += 1
            continue
        if m.index in nudges:
            pos = pos + nudges[m.index]         # an overlay FM1 laid on another surface closer than OVERLAY_GAP
            layered[0] += 1
        tris_fm1 = list(tris)                   # (the window backing is built on FM1's own triangles)
        if m.index in tri_moves:                # (appended vertices: the window backing's numbers stay FM1's)
            pos, nrm, uv0, lm, tris = apply_tri_fixes(pos, nrm, uv0, lm, list(tris), tri_moves[m.index], set())
            strip = None
        # (a mesh FM1 draws with no diffuse texture, `terrain117`, a 19 m2 ground patch with nothing under it: a plain
        # grey one)
        dname = arc.entries[m.diffuse]["name"] if m.diffuse is not None else ""
        dkey = m.diffuse if m.diffuse is not None else NO_DIFFUSE_KEY
        shell = None
        sm = re.search(TUNNEL_SHELL_TEX, dname)
        if sm and tri_scene is not None:
            # a second wall beyond each tunnel wall and each low panel of the open side, facing the road and
            # TUNNEL_SHELL_H high: a camera that a swerve takes through the wall or out of the open side stays between
            # concrete walls (FM4's tunnels are cut in rock; FM1's has nothing beyond its open side)
            shell = tunnel_shell(pos, nrm, uv0, lm, list(tris),
                                 TUNNEL_SHELL + (0.5 if sm.group(1) == "lower" else 0.0), tri_scene, m.index)
        in_pools = _TUNNEL_LAMPS is not None and bool(re.search(TUNNEL_TEX, dname))
        if in_pools:
            # the shell cut so a vertex can carry the pool round a lamp (TUNNEL_LIGHT, below)
            pos, nrm, uv0, tris = cut_triangles(np.asarray(pos), np.asarray(nrm), np.asarray(uv0), list(tris), TUNNEL_EDGE)
            lm = None
            strip = None
        if re.search(TWO_SIDED_TEX, dname) or (re.search(r"int(win|erior)?s?(\d|_|$)", m.name.lower()) and cls in (1, 6)):
            # (and FM1's room interiors behind windows: seen through a window from the side their faces point away and
            # were culled, and the sky showed through the room, F10 11643 s4_rx2_bldg_interior)
            # back faces: FM4's chase cameras do not collide with the track (FM4's tunnels sit in solid rock), so
            # after a wall hit in FM1's thin tunnel the camera ends up outside it and saw the open ground through
            # the single-sided walls. The outside now shows the wall.
            n0 = len(pos)
            pos = np.concatenate([pos, pos])
            if m.name in INTERIOR_FIGHTS:
                # the added back faces OVERLAY_NUDGE behind FM1's faces (away from the side they face), so they lose
                # to a facade panel FM1 laid on the same plane (INTERIOR_FIGHTS)
                pos[n0:] += nrm / np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9) * OVERLAY_NUDGE
            nrm = np.concatenate([nrm, -nrm])
            uv0 = np.concatenate([uv0, uv0])
            if lm is not None:
                lm = np.concatenate([lm, lm])
            tris = list(tris) + [(a + n0, c + n0, b + n0) for a, b, c in tris]
            strip = None
            two_sided[0] += 1
        if tri_scene is not None and m.name.startswith("grdrl") and re.search(RAIL_TEX, dname):
            rb = rail_backing(pos, nrm, list(tris), tri_scene, m.index, ai_xy)
            if rb is not None:
                rpos, rnrm, rtris = rb
                rp = Piece(m.name + "_railback", rpos, rnrm, np.zeros((len(rpos), 2)), None, rtris, None)
                rp.lm_ent = None
                rc_ = rpos.mean(0)
                add(("opaque", RAIL_KEY, "grey", (int(rc_[0] // TILE), int(rc_[2] // TILE))), rp)
                railback[0] += 1
        uv0 = _shift_uv(uv0)
        tmpl = "alpha" if (m.alpha_test or cls in (11, 1)) else "opaque"
        road_flat = (_ROAD_SHADOWS and tmpl == "opaque" and not in_pools and tri_scene is not None and re.match(_ROAD_MESH, m.name)
                     and np.abs(np.asarray(nrm)[:, 1]).mean() > 0.8)
        # (cfg "road_lines_receive", FM1's road paint, class 11, cut as the street is; its sunlit part on "roadline")
        line_flat = (_ROAD_SHADOWS and _ROAD_LINES and tmpl == "alpha" and cls == 11 and not in_pools and tri_scene is not None
                     and np.abs(np.asarray(nrm)[:, 1]).mean() > 0.8)
        c = pos.mean(0)
        tile = (int(c[0] // TILE), int(c[2] // TILE))
        if in_pools:
            key = (tmpl, dkey, TUNNEL_LIGHT, tile)
            lm = tunnel_pool_uv(pos, _TUNNEL_LAMPS)
            pooled[0] += 1
        elif m.lightmap is not None and INTERIOR_LM_TEX in arc.entries[m.lightmap]["name"]:
            # FM1's lit rooms behind the windows: one flat lightmap of 0.285, 2.6 x the walls'; through FM4's
            # lerp(DarkColor, LightColor, lightmap) at dusk that read dark, so they get a brighter constant one
            # (0.7, about 0.1 % of pixels clip, no bloom)
            key = (tmpl, dkey, INTERIOR_LM_KEY, tile)
            lm = None
            interiors[0] += 1
        elif m.lightmap is not None and lm is not None:
            if lm.min() >= -0.01 and lm.max() <= 1.01:
                # the tile's lightmap atlas (build_scene packs it; the key gets its page there)
                key = (tmpl, dkey, "atlas", tile)
            else:
                key = (tmpl, dkey, m.lightmap, None)       # a wrapping lightmap keeps its own texture
        else:
            key = (tmpl, dkey, "white" if cls in BRIGHT_CLASSES else "grey", tile)
            lm = None
        if road_flat or line_flat:
            rest_tris = tris
            if bake_pts is not None:
                # cfg "road_bake": the triangles of the baked stretch, uncut, all on the tile's baked page (road_bake_pieces); not those
                # under a roof or deck (the straight-up rule at their centre): tunnels and bridges keep today's light
                T_ = np.array(tris, int).reshape(-1, 3)
                inside = _bake_mask(pos, T_, bake_pts)
                roofed = np.zeros(len(T_), bool)
                if inside.any():
                    k_ = np.nonzero(inside)[0]
                    roofed[k_[road_rays(np.asarray(pos, float)[T_[k_]].mean(1), _ROAD_COVER["occ"], None)[1]]] = True
                    inside &= ~roofed
                # ("tunnel_ramp": the street under a roof or deck baked too, a piece of its own, so the shade deepens from the
                # mouth into the roof's own light instead of meeting it on the triangles' edge; the road paint there as before)
                roofed &= bool(_ROAD_BAKE.get("tunnel_ramp")) and not line_flat
                for sel_, under in ((inside, False), (roofed, True)):
                    if not sel_.any():
                        continue
                    used, inv = np.unique(T_[sel_], return_inverse=True)
                    pb = Piece(m.name, np.asarray(pos)[used], np.asarray(nrm)[used], np.asarray(uv0)[used],
                               None if lm is None else np.asarray(lm)[used], [tuple(x) for x in inv.reshape(-1, 3).tolist()], None)
                    pb.lm_ent = m.lightmap
                    if _ROAD_BAKE.get("tunnel_ramp"):
                        pb.lm_kind, pb.roofed, pb.paint = key[2], under, line_flat
                    # (under a roof, a page of its own: the back straight crosses above the tunnel, one page can't hold both)
                    add(("roadline" if line_flat else "road", key[1], ("roadbake", tile) + (("roof",) if under else ()), tile), pb)
                if inside.any() or roofed.any():
                    rest_tris = [tuple(x) for x in T_[~(inside | roofed)].tolist()]
                    strip = None
            # (cfg "road_shade_fade": the paint keeps the cut at 0.5, the old line: its own light is white or grey, which the fading
            # lightmap cannot keep under a vertex colour of 1)
            for part_ in (road_parts(pos, nrm, uv0, lm, rest_tris, strip, m.index, fade=not line_flat) if rest_tris else []):
                tk_, pp_, pn_, pu_, pl_, pt_, ps_ = part_[:7]
                p = Piece(m.name, pp_, pn_, pu_, pl_, pt_, ps_)
                p.lm_ent = m.lightmap
                if tk_ == "roadfade":
                    p.fade = part_[7]
                if tk_ == "roadfade":
                    # the band on the fading lightmap (road_fade_pieces)
                    p.lm_kind = key[2]
                    add(("road",) + key[1:2] + (ROAD_FADE,) + key[3:], p)
                    continue
                if line_flat:
                    tk_ = "roadline" if tk_ == "road" else "alpha"
                add((tk_,) + key[1:], p)
        else:
            lens = lamp_lens_tris(dname, uv0, tris) if _STREET_LAMPS and cls == 18 else []
            if lens:
                used, inv = np.unique(np.array(lens, int), return_inverse=True)
                q = Piece(m.name, np.asarray(pos)[used], np.asarray(nrm)[used], np.asarray(uv0)[used], np.full((len(used), 2), 0.5),
                          [tuple(t) for t in inv.reshape(-1, 3).tolist()], None)
                q.lm_ent = None
                add((tmpl, dkey, LAMP_LIGHT, tile), q)
                lamp_tris[0] += len(lens)
            rest = [t for t in tris if tuple(t) not in set(map(tuple, lens))] if lens else tris
            if rest:
                p = Piece(m.name, pos, nrm, uv0, lm, rest, None if lens else strip)
                p.lm_ent = m.lightmap
                add(key, p)
        if m.name in DRUM_CAPS:
            cap = drum_cap(pos, m.name)
            if cap is not None:
                add(("opaque", NO_DIFFUSE_KEY, "grey", tile), cap)
                capped[0] += 1
        if shell is not None:
            spos, snrm, suv, slm, stris = shell
            if in_pools:
                slm = np.full((len(spos), 2), [0.5 / TUNNEL_LIGHT_LEVELS, 0.5])      # no lamp out there: the ramp's foot
            s = Piece(m.name + "_shell", spos, snrm, _shift_uv(suv), slm if lm is not None else None, stris, None)
            s.lm_ent = m.lightmap
            add(key, s)
            shelled[0] += 1
        layers = []
        if m.index in backing:
            layers.append(("_backing",) + tuple(backing[m.index]) + (BACKING_FLUSH,))
        if proof is None and m.index in getattr(backing_depths, "deep", {}):
            ks_, off_, depth_ = backing_depths.deep[m.index]
            layers.append(("_backing_rooms", ks_, off_, depth_))       # behind the rooms (BACKING_CORNERS)
            deep_backed[0] += len(ks_)
        for suffix, which, boff, depth in layers:
            # a dark backing behind an alpha-cut facade: FM1 builds many towers as a facade with its windows cut out
            # (1-bit alpha) and interiors only for the lower floors; above them the windows showed the sky
            # (a tower drawn as its frame only)
            tl = tris_fm1
            if m.name in BACKING_CORNERS:
                # each face's backing straight behind it up to the corner (face_backing)
                bpos, bnrm_, bt = face_backing(pos, nrm, [tl[k] for k in which], depth)
                nrm_b = bnrm_
            else:
                bpos = pos[:len(boff)] - boff
                nrm_b = nrm
                # both sides (the template draws one side only): out along the facade's normals, and in, so a ray that
                # meets it from inside an open shell sees it too
                bt = []
                for k in which:
                    a, b_, c = tl[k]
                    g = np.cross(bpos[b_] - bpos[a], bpos[c] - bpos[a])
                    bt.append((a, b_, c) if g @ (nrm[a] + nrm[b_] + nrm[c]) >= 0 else (a, c, b_))
            n0 = len(bpos)
            out_only = building_key(m.name) in BACKING_OUT_ONLY
            if out_only:
                bn = nrm_b[:n0]
            else:
                bpos = np.concatenate([bpos, bpos])
                bn = np.concatenate([nrm_b[:n0], -nrm_b[:n0]])
                bt += [(a + n0, c + n0, b_ + n0) for a, b_, c in bt]
            b = Piece(m.name + suffix, bpos, bn, np.zeros((len(bpos), 2)), None, bt, None)
            b.lm_ent = None
            add(("opaque", BACKING_KEY, "grey", tile), b)
            backed[0] += suffix == "_backing"
        if (m.name, m.index) in END_WALLS and m.diffuse is not None and tri_scene is not None:
            ews = [end_wall(pos, nrm, uv0, tris_fm1, k_, room_of=lambda p, d, _mi=m.index:
                            _room_behind(tri_scene, mesh_of, p, d, _mi)) for k_ in END_WALLS[(m.name, m.index)]]
            for src, (ep, en, eu, et) in [kv for ew in ews for kv in (ew or {}).items()]:
                if src is None:
                    key_ = ("opaque", m.diffuse, "grey", tile)
                else:
                    rm = mesh_of[src]
                    lmk = INTERIOR_LM_KEY if (rm.lightmap is not None and INTERIOR_LM_TEX in
                                              arc.entries[rm.lightmap]["name"]) else "grey"
                    key_ = ("opaque", rm.diffuse if rm.diffuse is not None else NO_DIFFUSE_KEY, lmk, tile)
                wp = Piece(m.name + "_endwall", ep, en, _shift_uv(eu), None, et, None)
                wp.lm_ent = None
                add(key_, wp)
                end_walls[0] += 1
        if (m.name, m.index) in ROOM_FILL and tri_scene is not None:
            rf = room_fill(pos, nrm, tris_fm1, lambda p, d, _mi=m.index: _room_behind(tri_scene, mesh_of, p, d, _mi),
                           *ROOM_FILL[(m.name, m.index)])
            for src, (fp_, fn_, fu_, ft_) in rf.items():
                rm = mesh_of[src]
                lmk = INTERIOR_LM_KEY if (rm.lightmap is not None and INTERIOR_LM_TEX in
                                          arc.entries[rm.lightmap]["name"]) else "grey"
                rp_ = Piece(m.name + "_roomfill", fp_, fn_, _shift_uv(fu_), None, ft_, None)
                rp_.lm_ent = None
                add(("opaque", rm.diffuse if rm.diffuse is not None else NO_DIFFUSE_KEY, lmk, tile), rp_)
                room_fills[0] += len(ft_)
    if proof is None:
        ground = ground_pieces(arc, meshes, ai_xy)
        cur[0] = -1
        for tile, p in ground:
            add(("opaque", p.diffuse_ent, "grey", tile), p)
        log(rep, f"ground fill: {len(ground)} tiles of a ground plane {GROUND_BELOW:g} m under the lowest road point "
                 f"(FM1 left the ground beside its open-sided tunnel and between some blocks unmodelled)")
        if ground and tri_scene is not None:
            sf = street_fill(tri_scene, ground[0][1].diffuse_ent)
            for tile, p in sf:
                add(("opaque", p.diffuse_ent, "grey", tile), p)
            log(rep, f"street fill: {sum(len(p.tris) // 2 for t, p in sf):,} cells of {STREET_FILL_CELL:g} m "
                     f"{STREET_FILL_BELOW:g} m under the street in {len(sf)} tiles (slits beside kerbs and walls)")
    if tree_crowns:
        tree_groups(arc, tree_crowns, groups, ai_xy, tree_sun, rep)
    log(rep, f"scene: {sum(len(v) for v in groups.values())} FM1 meshes in {len(groups)} FM4 objects; left out: "
             + ", ".join(f"{k} {v}" for k, v in skipped.most_common()))
    log(rep, f"coplanar layers: FM1's geometry kept in place; {n_close} overlapping pairs closer than {OVERLAY_GAP * 1000:g} mm, "
             f"{layered[0]} overlays moved {OVERLAY_NUDGE * 1000:g} mm along their face, {len(left_exact)} left exact (they share "
             f"vertices with other meshes): {left_exact[:20]}; "
             f"{two_sided[0]} tunnel surfaces given back faces; {backed[0]} alpha-cut facades given a dark backing "
             f"{BACKING_FLUSH * 100:g} cm behind them (flush, mitred, two-sided); {shelled[0]} tunnel walls / open-side panels given an outer wall "
             f"{TUNNEL_SHELL:g} m out where FM1 has none and no road lies under it; {interiors[0]} lit interiors on a "
             f"constant lightmap of {INTERIOR_LM:g}; {railback[0]} guardrails at a drop given a panel behind; "
             f"back-to-back alpha copies moved apart: {layer_stats['triangles moved']}; {capped[0]} drum bands given an "
             f"underside (DRUM_CAPS); window triangles backed from the texel test (BACKING_DENSE): "
             f"{getattr(backing_depths, 'dense', [])}; {deep_backed[0]} window triangles with a room close behind given a "
             f"backing behind the rooms (BACKING_CORNERS); {end_walls[0]} end walls at open facade ends (END_WALLS); "
             f"{room_fills[0]} room-fill triangles behind window faces (ROOM_FILL)")
    if _TUNNEL_CENTRE:
        # the centre lamps: in the wall lamps' objects' group kind, so the sign lightmap takes them too (sign_columns)
        lm_ = _TUNNEL_CENTRE["mesh"]
        cls_ = lm_.material & 0xFF
        tk_ = "alpha" if (lm_.alpha_test or cls_ in (11, 1)) else "opaque"
        for k, (c_, along) in enumerate(_TUNNEL_CENTRE["row"]):
            p_ = tunnel_centre_piece(c_, along, _TUNNEL_CENTRE["bright"], _TUNNEL_CENTRE["dark"], f"tunnel_centre_lamp_{k}")
            p_.src = lm_.index
            groups.setdefault((tk_, lm_.diffuse, "white", (int(c_[0] // TILE), int(c_[2] // TILE))), []).append(p_)
        log(rep, f"tunnel: {pooled[0]} shell meshes on the pool lightmap at {TUNNEL_DIM:g} diffuse, {len(_TUNNEL_CENTRE['row'])} centre lamps")
    if lamp_tris[0]:
        log(rep, f"street lamps: {lamp_tris[0]} lens triangles at gain {_STREET_LAMPS:g}")
    return groups, skipped


class SrcName(str):
    """A piece's name that also carries its FM1 mesh index (`src`, -1 for generated pieces)."""

    def __new__(cls, name, src):
        s = super().__new__(cls, name)
        s.src = src
        return s


def tunnel_cells(pieces):
    """[[Piece]] per TUNNEL_CELL square: the pieces' triangles by where their centres lie, so each square is an object of its own."""
    cells = collections.defaultdict(list)
    for p in pieces:
        pos, T = np.asarray(p.pos), np.array(p.tris, int)
        at = (pos[T].mean(1)[:, [0, 2]] // TUNNEL_CELL).astype(int)
        for k in np.unique(at, axis=0):
            used, inv = np.unique(T[(at == k).all(1)], return_inverse=True)
            q = Piece(p.name, pos[used], np.asarray(p.nrm)[used], np.asarray(p.uv0)[used], None if p.lm is None else np.asarray(p.lm)[used],
                      [tuple(t) for t in inv.reshape(-1, 3).tolist()], None)
            q.__dict__.update({a: v for a, v in vars(p).items() if a not in vars(q)})
            cells[tuple(k.tolist())].append(q)
    return [cells[k] for k in sorted(cells)]


def merge_pieces(pieces, limit=0xFFFE, ilimit=0xFFFF):
    """[(positions, normals, uv0, lightmap uv or None, primitive, indices, triangle list, names)] of pieces merged
    into parts of under `limit` vertices and `ilimit` indices (DRAW_INDX's count is 16 bits): strips joined by
    0xFFFF restarts (FM4's strip form), lists as lists."""
    out = []
    strips = [p for p in pieces if p.strip is not None]
    lists = [p for p in pieces if p.strip is None]
    for kind, ps in (("strip", strips), ("list", lists)):
        cur = []
        nv = ni = 0
        for p in ps + [None]:
            pi = 0 if p is None else (len(p.strip) + 1 if kind == "strip" else 3 * len(p.tris))
            if p is not None and pi > ilimit:
                raise ValueError(f"{p.name}: {pi} indices in one FM1 mesh")
            if p is None or (cur and (nv + len(p.pos) > limit or ni + pi > ilimit)):
                if cur:
                    pos = np.concatenate([q.pos for q in cur])
                    nrm = np.concatenate([q.nrm for q in cur])
                    uv0 = np.concatenate([q.uv0 for q in cur])
                    lms = [q.lm for q in cur]
                    lm = None if any(x is None for x in lms) else np.concatenate(lms)
                    idx, tri, base = [], [], 0
                    for q in cur:
                        if kind == "strip":
                            if idx and q.strip:
                                idx.append(0xFFFF)
                            idx += [base + i for i in q.strip]
                        else:
                            idx += [base + i for t in q.tris for i in t]
                        tri += [(base + a, base + b, base + c) for a, b, c in q.tris]
                        base += len(q.pos)
                    # (pieces with a vertex colour, cfg "road_sun_lift": theirs as a ninth item, white for the others)
                    cols = [getattr(q, "colour", None) for q in cur]
                    colour = () if all(c is None for c in cols) else (np.concatenate(
                        [np.full((len(q.pos), 4), 255, np.uint8) if c is None else c for q, c in zip(cur, cols)]),)
                    out.append((pos, nrm, uv0, lm, 6 if kind == "strip" else 4, idx, tri,
                                [SrcName(q.name, getattr(q, "src", -1)) for q in cur]) + colour)
                cur, nv, ni = [], 0, 0
                if p is None:
                    break
            if len(p.pos) > limit:
                raise ValueError(f"{p.name}: {len(p.pos)} vertices in one FM1 mesh")
            cur.append(p)
            nv += len(p.pos)
            ni += pi
    return out


# -- lightmap atlases --------------------------------------------------------------------------------------------
def _c565_np(v):
    v = v.astype(np.int32)
    return np.stack([(v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31], -1)


def decode_dxt_np(data, w, h, fmt):
    """(h, w, 4) uint8 RGBA of one linear DXT1 / DXT5 level (numpy; fm1track.decode_dxt's rules). In C when the library
    is there (the same texels)."""
    nat = _track_native()
    if nat is not None:
        out = nat.decode_dxt_image(data, w, h, fmt)
        if out is not None:
            if nat.CHECK:
                nat.check("decode_dxt_image", out, np.ascontiguousarray(decode_dxt_np_py(data, w, h, fmt)))
            return out
    return decode_dxt_np_py(data, w, h, fmt)


def decode_dxt_np_py(data, w, h, fmt):
    """decode_dxt_np in numpy (the reference of the C)."""
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    bs = 8 if fmt == "DXT1" else 16
    a = np.frombuffer(data, np.uint8, bw * bh * bs).reshape(bw * bh, bs)
    cb = a[:, -8:]
    c0 = cb[:, 0].astype(np.uint16) | (cb[:, 1].astype(np.uint16) << 8)
    c1 = cb[:, 2].astype(np.uint16) | (cb[:, 3].astype(np.uint16) << 8)
    bits = cb[:, 4:8].copy().view("<u4").reshape(-1)
    C0, C1 = _c565_np(c0), _c565_np(c1)
    four = (c0 > c1) | (fmt == "DXT5")
    pal = np.stack([C0, C1, np.where(four[:, None], (2 * C0 + C1) // 3, (C0 + C1) // 2),
                    np.where(four[:, None], (C0 + 2 * C1) // 3, 0)], 1)
    idx = (bits[:, None] >> (2 * np.arange(16, dtype=np.uint32))[None, :]) & 3
    rgb = np.take_along_axis(pal, idx[:, :, None].astype(np.int64).repeat(3, 2), 1)
    if fmt == "DXT5":
        a0, a1 = a[:, 0].astype(np.int32), a[:, 1].astype(np.int32)
        ib = np.zeros(len(a), np.uint64)
        for k in range(6):
            ib |= a[:, 2 + k].astype(np.uint64) << np.uint64(8 * k)
        ai = ((ib[:, None] >> (3 * np.arange(16, dtype=np.uint64))[None, :]) & np.uint64(7)).astype(np.int64)
        tab = np.zeros((len(a), 8), np.int32)
        tab[:, 0], tab[:, 1] = a0, a1
        gt = a0 > a1
        for i in range(6):
            tab[:, 2 + i] = np.where(gt, ((6 - i) * a0 + (1 + i) * a1) // 7, ((4 - i) * a0 + (1 + i) * a1) // 5 if i < 4 else 0)
        tab[:, 7] = np.where(gt, tab[:, 7], 255)
        alpha = np.take_along_axis(tab, ai, 1)
    else:
        alpha = np.where((~four)[:, None] & (idx == 3), 0, 255)
    px = np.concatenate([rgb, alpha[:, :, None]], 2).astype(np.uint8)
    return px.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, 4)[:h, :w]


ATLAS_PAD = 8                 # texels of edge copy round each lightmap: a multiple of 4 keeps every DXT block to one lightmap
# (with 2 a block mixed two lightmaps and its shared colours drew light lines along mesh edges), and
# 8 holds through the first mips
ATLAS_MAX = 2048


def pack_atlas(sizes, max_side=None):
    """Shelf packing of (w, h) rectangles (padding included) into square power-of-two pages of up to ATLAS_MAX:
    ([page side], {index: (page, x, y)})."""
    top_side = max_side or ATLAS_MAX
    order = sorted(range(len(sizes)), key=lambda i: (-sizes[i][1], -sizes[i][0]))
    area = sum(w * h for w, h in sizes)
    side = 128
    while side < top_side and side * side < area * 1.15:
        side *= 2
    pages, place = [], {}
    shelves = []                  # per page: [(y, height, x used)]
    for i in order:
        w, h = sizes[i]
        if w > top_side or h > top_side:
            raise ValueError(f"texture {w}x{h} over the atlas page")
        done = False
        for pg, sh in enumerate(shelves):
            for k, (y, hh, x) in enumerate(sh):
                if h <= hh and x + w <= pages[pg]:
                    place[i] = (pg, x, y)
                    sh[k] = (y, hh, x + w)
                    done = True
                    break
            if done:
                break
            top = sh[-1][0] + sh[-1][1] if sh else 0
            if top + h <= pages[pg] and w <= pages[pg]:
                sh.append((top, h, w))
                place[i] = (pg, 0, top)
                done = True
                break
        if not done:
            pages.append(max(side, 1 << (max(w, h) - 1).bit_length()))
            shelves.append([(0, h, w)])
            place[i] = (len(pages) - 1, 0, 0)
    # the last page holds the leftovers: the smallest square side they fit in
    if len(pages) > 1:
        last = len(pages) - 1
        mine = [i for i in place if place[i][0] == last]
        for s in (128, 256, 512, 1024):
            if s >= pages[last]:
                break
            sub_pages, sub_place = pack_atlas_side([sizes[i] for i in mine], s)
            if len(sub_pages) == 1:
                pages[last] = s
                for k, i in enumerate(mine):
                    place[i] = (last, sub_place[k][1], sub_place[k][2])
                break
    return pages, place


def pack_atlas_side(sizes, side):
    """Shelf packing into pages of exactly `side` (pack_atlas's leftover page)."""
    order = sorted(range(len(sizes)), key=lambda i: (-sizes[i][1], -sizes[i][0]))
    pages, place, shelves = [], {}, []
    for i in order:
        w, h = sizes[i]
        if w > side or h > side:
            return [0, 0], {}
        done = False
        for pg, sh in enumerate(shelves):
            for k, (y, hh, x) in enumerate(sh):
                if h <= hh and x + w <= side:
                    place[i] = (pg, x, y)
                    sh[k] = (y, hh, x + w)
                    done = True
                    break
            if done:
                break
            top = sh[-1][0] + sh[-1][1]
            if top + h <= side:
                sh.append((top, h, w))
                place[i] = (pg, 0, top)
                done = True
                break
        if not done:
            pages.append(side)
            shelves.append([(0, h, w)])
            place[i] = (len(pages) - 1, 0, 0)
    return pages, place


def packing_order(groups):
    """The groups as the atlases pack them: a "roadline" group (cfg "road_lines_receive") taken with its "alpha" group, in the order
    and with the pieces' order (by FM1 mesh) the paint had all on "alpha", so the lightmap and diffuse pages come out as they were."""
    if not any(k[0] == "roadline" for k in groups):
        return list(groups.items())
    out = collections.OrderedDict()
    for k, pieces in groups.items():
        out.setdefault(("alpha",) + k[1:] if k[0] == "roadline" else k, []).append(pieces)
    return [(k, ps[0] if len(ps) == 1 else sorted((p for q in ps for p in q), key=lambda p: getattr(p, "src", -1)))
            for k, ps in out.items()]


def build_atlases(arc, groups, rep):
    """Pack the lightmaps of each tile's atlas groups into pages; remap those pieces' lightmap uv into their page and
    regroup them under (template, diffuse, ('atlas', tile, page), tile). Returns (groups, {page key: RGBA})."""
    by_tile = collections.defaultdict(dict)                 # tile -> {lightmap entry: None}
    for (tk, d, l, tile), pieces in packing_order(groups):
        if l == "atlas":
            for p in pieces:
                by_tile[tile][p.lm_ent] = None
    images, where = {}, {}
    decoded = {}
    for tile, ents in by_tile.items():
        ents = list(ents)
        imgs = []
        for e in ents:
            if e not in decoded:
                fmt, w, h, levels = texture_chain(arc.data(e))
                decoded[e] = decode_dxt_np(levels[0], w, h, fmt)
            imgs.append(decoded[e])
        sizes = [(im.shape[1] + 2 * ATLAS_PAD, im.shape[0] + 2 * ATLAS_PAD) for im in imgs]
        pages, place = pack_atlas(sizes)
        canvases = [np.zeros((s, s, 4), np.uint8) for s in pages]
        for i, (e, im) in enumerate(zip(ents, imgs)):
            pg, x, y = place[i]
            padded = np.pad(im, ((ATLAS_PAD, ATLAS_PAD), (ATLAS_PAD, ATLAS_PAD), (0, 0)), mode="edge")
            canvases[pg][y:y + padded.shape[0], x:x + padded.shape[1]] = padded
            s = pages[pg]
            where[(tile, e)] = (pg, (x + ATLAS_PAD) / s, (y + ATLAS_PAD) / s, im.shape[1] / s, im.shape[0] / s)
        for pg, cv in enumerate(canvases):
            images[("atlas", tile, pg)] = cv
    lifted = road_lift_pages(groups, decoded, rep) if _ROAD_LIFT is not None else {}
    if _ROAD_BAKE:
        images.update(road_bake_pieces(groups, rep, arc))
    out = collections.OrderedDict()
    for (tk, d, l, tile), pieces in groups.items():
        if l != "atlas":
            out.setdefault((tk, d, l, tile), []).extend(pieces)
            continue
        for p in pieces:
            # (cfg "road_sun_lift": the sunlit street on its lifted copy, road_lift_pages; the pages above stay as they were)
            kind, w_ = ("atlas_sun", lifted["where"]) if tk in LIFT_TEMPLATES and lifted else ("atlas", where)
            pg, ox, oy, sx, sy = w_[(tile, p.lm_ent)]
            p.lm = np.c_[ox + p.lm[:, 0] * sx, oy + p.lm[:, 1] * sy]
            out.setdefault((tk, d, (kind, tile, pg), tile), []).append(p)
    if lifted:
        images.update(lifted["images"])
    log(rep, f"lightmap atlases: {len(decoded)} FM1 lightmaps in {len(images)} pages over {len(by_tile)} tiles of "
             f"{TILE:g} m (sides {sorted(Counter(im.shape[0] for im in images.values()).items())})")
    return out, images


def road_lift_plain(groups, rep):
    """cfg "road_sun_lift": the lifted pieces on a lightmap of no texture of FM1's own ("white" / "grey": FM1's road paint has none) on a
    solid one at ROAD_LIFT_TOP, as the lifted street reads at its reference, with the vertex colour that keeps their light as it was
    (lerp(Dark, Light, level) / lerp(Dark, Light, the solid's level as the gamma fetch reads it), over ROAD_LIFT_GAIN, times the sun's
    brightening, road_sun_gain), so a car's shadow takes them as it takes the street round them."""
    dark, light = _ROAD_LIFT["dark"], _ROAD_LIFT["light"]
    top = np.asarray(_ROAD_LIFT.get("top", ROAD_LIFT_TOP), float)
    rgb = tuple(int(round(float(x))) for x in _gamma_inverse_np(top) * 255.0)
    key = ("solid",) + rgb
    lv = decode_dxt_np(solid_levels(MIN_LONG, MIN_SIDE, rgb)[0], MIN_LONG, MIN_SIDE, "DXT1")
    read = _gamma_read(lv[0, 0, :3].astype(np.float64) / 255.0)
    out, n = collections.OrderedDict(), 0
    for (tk, d, l, tile), pieces in groups.items():
        if tk in LIFT_TEMPLATES and l in ("white", "grey"):
            level = _gamma_read(np.array((255, 255, 255) if l == "white" else GREY_LIGHTMAP, float) / 255.0)
            v = (dark + (light - dark) * level) / (dark + (light - dark) * read) / lift_gain()
            for p in pieces:
                sun = road_sun_gain(np.asarray(p.pos, float))
                p.colour = np.c_[np.full(len(p.pos), 255, np.uint8),
                                 np.clip(np.rint(255.0 * v[None, :] * sun[:, None]), 1, 255).astype(np.uint8)]
                p.lm = None
            n += len(pieces)
            out.setdefault((tk, d, key, tile), []).extend(pieces)
        else:
            out.setdefault((tk, d, l, tile), []).extend(pieces)
    if n:
        log(rep, f"road sun lift: {n} pieces without a lightmap of their own (road paint) on a solid {rgb} (reads "
                 f"{np.round(read, 3).tolist()})")
    return out


def road_sun_gain(q):
    """cfg "road_sun_lift" "sun" (default 1: none): the sunlit street's light times this, so the sun shows on the road and the car's
    shadow ends where it does; from 1 where the sun map's value crosses 0.5 (road_parts' cut, so the street meets its shaded part as it
    was) to all of it ROAD_SUN_BAND deeper into the sun (the map's 0..1, averaged over about 6 m: 0.15 is about 1 m)."""
    gain = float(_ROAD_LIFT.get("sun", 1.0))
    if gain == 1.0 or _ROAD_COVER is None or not len(q):
        return np.ones(len(q))
    return 1.0 + (gain - 1.0) * np.clip((0.5 - road_shade_at(q)) / ROAD_SUN_BAND, 0.0, 1.0)


def road_shade_at(q):
    """The sun map's value (0 sun .. 1 shade) at each point of `q`, from its six nearest points in 3D as road_parts reads it."""
    cov = _ROAD_COVER
    pts, shade = cov["pts"], cov["shade"]
    cell = 30.0
    key = np.floor(pts[:, [0, 2]] / cell).astype(np.int64)
    bins = collections.defaultdict(list)
    for i, k in enumerate(map(tuple, key)):
        bins[k].append(i)
    bins = {k: np.array(v) for k, v in bins.items()}
    out = np.ones(len(q))
    qk = np.floor(q[:, [0, 2]] / cell).astype(np.int64)
    for k in set(map(tuple, qk)):
        sel = np.nonzero((qk[:, 0] == k[0]) & (qk[:, 1] == k[1]))[0]
        near = np.concatenate([bins.get((k[0] + dx, k[1] + dz), np.zeros(0, int)) for dx in (-1, 0, 1) for dz in (-1, 0, 1)])
        if len(near) == 0:
            continue
        P, S = pts[near], shade[near]
        for i in range(0, len(sel), 256):
            s_ = sel[i:i + 256]
            d = ((q[s_, None, :] - P[None, :, :]) ** 2).sum(2)
            kk = min(6, d.shape[1])
            nn = np.argpartition(d, kk - 1, axis=1)[:, :kk]
            w = 1.0 / (np.take_along_axis(d, nn, 1) + 0.5)
            out[s_] = (w * S[nn]).sum(1) / w.sum(1)
    return out


def road_lift_pages(groups, decoded, rep):
    """cfg "road_sun_lift" (_ROAD_LIFT): {"where": {(tile, entry): (page, x, y, w, h)}, "images": {("atlas_sun", tile, page): RGBA}}, the
    lightmaps of the "road" template's pieces lifted, packed per tile as the atlas packs, and each such piece's vertex colour (`colour`,
    (n, 4) bytes A, R, G, B). The lift is local, as Tokyo's street light runs from 0.04 (the median at the pieces' vertices) to 0.5: at
    each vertex a reference level R, the brightest texel near it (3 x 3) within ROAD_LIFT_RADIUS m, that mean within the radius again (a
    slow field); the vertex colour v = lerp(Dark, Light, R) / lerp(Dark, Light, top) per channel (ROAD_LIFT_TOP; in 1/255 steps); the
    gain g = 1 / v, laid into the lightmap's texels from the vertices (bake_raster of v, so v x g is 1 across a triangle as at its
    corners) and lm' = a + g lm with a = Dark (g - 1) / (Light - Dark): lerp(Dark, Light, lm') v = lerp(Dark, Light, lm), and a texel at
    R reads `top`. Texels above R clip there. (A copy at twice the resolution was not needed: the renderer's filtering before the gamma
    curve moves the lit road 3 % at the 99th percentile, 2x or 4x the same, by emulation over these lightmaps.)"""
    dark, light = _ROAD_LIFT["dark"], _ROAD_LIFT["light"]
    radius = float(_ROAD_LIFT.get("radius", ROAD_LIFT_RADIUS))
    by_tile = collections.defaultdict(dict)
    road = []
    for (tk, d, l, tile), pieces in groups.items():
        if tk not in LIFT_TEMPLATES or l != "atlas":
            continue
        for p in pieces:
            by_tile[tile][p.lm_ent] = None
            road.append(p)
    if not road:
        return {}
    lin_of = {e: _gamma_read(decoded[e][..., :3].astype(np.float64) / 255.0) for t_ in by_tile.values() for e in t_}
    # the brightest texel of the 3 x 3 round each vertex's
    near_max = {}
    for e, lin in lin_of.items():
        p_ = np.pad(lin, ((1, 1), (1, 1), (0, 0)), mode="edge")
        h, w = lin.shape[:2]
        near_max[e] = np.max([p_[dy:dy + h, dx:dx + w] for dy in range(3) for dx in range(3)], axis=0)
    xz, top = [], []
    for p in road:
        h, w = lin_of[p.lm_ent].shape[:2]
        x = np.clip((np.asarray(p.lm[:, 0]) * w).astype(int), 0, w - 1)
        y = np.clip((np.asarray(p.lm[:, 1]) * h).astype(int), 0, h - 1)
        top.append(near_max[p.lm_ent][y, x])
        xz.append(np.asarray(p.pos, float)[:, [0, 2]])
    xz, top = np.concatenate(xz), np.concatenate(top)
    cell = np.floor(xz / radius).astype(np.int64)
    order = collections.defaultdict(list)
    for i, c in enumerate(map(tuple, cell)):
        order[c].append(i)
    order = {k: np.array(v) for k, v in order.items()}

    def around(i):
        c = cell[i]
        cand = np.concatenate([order.get((c[0] + dx, c[1] + dz), np.zeros(0, int)) for dx in (-1, 0, 1) for dz in (-1, 0, 1)])
        return cand[np.hypot(*(xz[cand] - xz[i]).T) <= radius]
    nbr = [around(i) for i in range(len(xz))]
    peak = np.array([top[n].max(0) for n in nbr])
    ref = np.array([peak[n].mean(0) for n in nbr])
    top = np.asarray(_ROAD_LIFT.get("top", ROAD_LIFT_TOP), float)
    v = (dark + (light - dark) * ref) / (dark + (light - dark) * top)
    # (stored over ROAD_LIFT_GAIN, the templates' diffuse factor, so a colour can pass 1: cfg "sun" below)
    v8 = np.clip(np.rint(255.0 * v / lift_gain()), 1, 255).astype(np.uint8)
    sun = road_sun_gain(np.concatenate([np.asarray(p.pos, float) for p in road]))
    k = 0
    geoms = collections.defaultdict(list)
    for p in road:
        n = len(p.pos)
        # the lift's gain comes from these colours alone (bake_raster, smooth over the texels); the sun's brightening only multiplies
        # the colours, so it can step at the cells' size (1.5 m at the cut) where the lightmap's texels are larger
        p.colour = np.c_[np.full(n, 255, np.uint8),
                         np.clip(np.rint(v8[k:k + n] * sun[k:k + n, None]), 1, 255).astype(np.uint8)]
        geoms[p.lm_ent].append((np.asarray(p.lm, float), np.array(p.tris, int).reshape(-1, 3),
                                np.c_[v8[k:k + n] / 255.0 * lift_gain(), np.ones(n)]))
        k += n
    lifted, crop, clipped, covered = {}, {}, 0, 0
    for e, gs in geoms.items():
        lin = lin_of[e]
        h, w = lin.shape[:2]
        field, have = bake_raster(w, h, gs)
        g = 1.0 / np.maximum(field[..., :3], 1.0 / 255.0)
        up = dark * (g - 1.0) / (light - dark) + g * lin
        clipped += int(((up > top).any(-1) & have).sum())
        covered += int(have.sum())
        out = decoded[e].copy()
        out[..., :3] = np.rint(_gamma_inverse_np(np.clip(up, 0.0, top)) * 255.0).astype(np.uint8)
        # only the part the sunlit cells read (their charts' box and 4 texels, on the DXT blocks): the copies stream in every
        # section beside the street's own lightmaps (a full copy took a section to the streaming cap)
        uv = np.concatenate([g_[0] for g_ in gs])
        x0, y0 = (np.floor(uv.min(0) * [w, h]).astype(int) - 4) // 4 * 4
        x1, y1 = -(-(np.ceil(uv.max(0) * [w, h]).astype(int) + 4) // 4) * 4
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, w), min(y1, h)
        crop[e] = (x0, y0, w, h)
        lifted[e] = out[y0:y1, x0:x1]
        if _ROAD_LIFT.get("keep_lifted") is not None:
            _ROAD_LIFT["keep_lifted"][e] = (lifted[e], x0, y0)     # (offline previews: the copy and where it sits)
    images, where = {}, {}
    for tile, ents in by_tile.items():
        ents = list(ents)
        imgs = [lifted[e] for e in ents]
        sizes = [(im.shape[1] + 2 * ATLAS_PAD, im.shape[0] + 2 * ATLAS_PAD) for im in imgs]
        pages, place = pack_atlas(sizes)
        canvases = [np.zeros((s, s, 4), np.uint8) for s in pages]
        for i, (e, im) in enumerate(zip(ents, imgs)):
            pg, x, y = place[i]
            padded = np.pad(im, ((ATLAS_PAD, ATLAS_PAD), (ATLAS_PAD, ATLAS_PAD), (0, 0)), mode="edge")
            canvases[pg][y:y + padded.shape[0], x:x + padded.shape[1]] = padded
            s = pages[pg]
            cx, cy, w, h = crop[e]
            # (the remap is ox + u w / s: the crop's origin taken off the offset)
            where[(tile, e)] = (pg, (x + ATLAS_PAD - cx) / s, (y + ATLAS_PAD - cy) / s, w / s, h / s)
        for pg, cv in enumerate(canvases):
            images[("atlas_sun", tile, pg)] = cv
    if _ROAD_FADE:
        road_fade_pieces(groups, decoded, lin_of, xz, peak, cell, order, radius, rep)
        images[ROAD_FADE] = road_fade_image()
    q = np.percentile(ref, [5, 50, 95], axis=0)
    log(rep, f"road sun lift: {len(road)} pieces, {len(xz):,} vertices; reference level (linear, p5 / p50 / p95 per channel) "
             f"{np.round(q, 3).tolist()}, vertex colour p50 {np.median(v8, 0).tolist()} / 255; {len(geoms)} FM1 lightmaps lifted in "
             f"{len(images)} pages (sides {sorted(Counter(im.shape[0] for im in images.values()).items())}); "
             f"{clipped / max(covered, 1):.2%} of the covered texels clip")
    return {"where": where, "images": images}


def road_fade_pieces(groups, decoded, lin_of, xz, peak, cell, order, radius, rep):
    """cfg "road_shade_fade": each band piece's lightmap uv on the ramp (road_fade_image) and its vertex colour. At a vertex with
    fade u (1 on the sunlit side, 0 on the shaded) the ramp's level runs from w_lo, where the street's own light (FM1's lightmap there,
    lm) sits (no shadow shows under ShadowColor; at least lm, so the colour stays at 1 or under), up to w_hi, the level the lifted
    copy (road_lift_pages) would give the vertex, so the band meets the lifted street without a step in the shadow's strength. The
    colour lerp(Dark, Light, lm) / lerp(Dark, Light, ramp) keeps the street's light as it was, texel for texel at the vertices; only how
    far a car's shadow caps it changes."""
    dark, light = _ROAD_LIFT["dark"], _ROAD_LIFT["light"]
    sc, top = _ROAD_LIFT["shadow"], np.asarray(_ROAD_LIFT.get("top", ROAD_LIFT_TOP), float)
    n_tex = ROAD_FADE_TEXELS
    band = [p for (tk, d, l, tile), ps in groups.items() if l == ROAD_FADE for p in ps]
    nv = 0
    for p in band:
        P = np.asarray(p.pos, float)
        n = len(P)
        lin = lin_of.get(p.lm_ent)
        if lin is None and p.lm_ent in decoded:
            lin = _gamma_read(decoded[p.lm_ent][..., :3].astype(np.float64) / 255.0)
        if p.lm is not None and lin is not None and p.lm_kind == "atlas":
            h_, w_ = lin.shape[:2]
            x = np.clip(np.asarray(p.lm[:, 0]) * w_ - 0.5, 0, w_ - 1)
            y = np.clip(np.asarray(p.lm[:, 1]) * h_ - 0.5, 0, h_ - 1)
            x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
            x1, y1 = np.minimum(x0 + 1, w_ - 1), np.minimum(y0 + 1, h_ - 1)
            fx, fy = (x - x0)[:, None], (y - y0)[:, None]
            lm = (lin[y0, x0] * (1 - fx) * (1 - fy) + lin[y0, x1] * fx * (1 - fy) + lin[y1, x0] * (1 - fx) * fy + lin[y1, x1] * fx * fy)
            p_ = np.pad(lin, ((1, 1), (1, 1), (0, 0)), mode="edge")
            near_max = np.max([p_[dy:dy + h_, dx:dx + w_] for dy in range(3) for dx in range(3)], axis=0)
            own = near_max[np.clip((np.asarray(p.lm[:, 1]) * h_).astype(int), 0, h_ - 1), np.clip((np.asarray(p.lm[:, 0]) * w_).astype(int), 0, w_ - 1)]
        else:
            level = _gamma_read(np.array((255, 255, 255) if p.lm_kind == "white" else GREY_LIGHTMAP, float) / 255.0)
            lm = np.tile(level, (n, 1))
            own = lm
        # the reference level as road_lift_pages makes it: the lifted vertices' peaks within the radius, else the vertex's own (by the
        # cells of `order`, a cell's band vertices at once)
        ref = own.astype(np.float64).copy()
        bc = np.floor(P[:, [0, 2]] / radius).astype(np.int64)
        for c in {tuple(x) for x in bc.tolist()}:
            sel = np.nonzero((bc[:, 0] == c[0]) & (bc[:, 1] == c[1]))[0]
            cand = np.concatenate([order.get((c[0] + dx, c[1] + dz), np.zeros(0, int)) for dx in (-1, 0, 1) for dz in (-1, 0, 1)])
            if not len(cand):
                continue
            d2 = ((P[sel][:, None, [0, 2]] - xz[cand][None, :, :]) ** 2).sum(2) <= radius * radius
            cnt = d2.sum(1)
            has = cnt > 0
            if has.any():
                ref[sel[has]] = (d2[has].astype(np.float64) @ peak[cand]) / cnt[has, None]
        v = (dark + (light - dark) * ref) / (dark + (light - dark) * top)
        v = np.clip(np.rint(255.0 * v / lift_gain()), 1, 255) / 255.0 * lift_gain()
        g = 1.0 / v
        lifted = np.clip(dark * (g - 1.0) / (light - dark) + g * lm, 0.0, top)
        span = np.maximum(top - sc, 1e-6)
        w_hi = np.clip(((lifted - sc) / span).mean(1), 0.0, 1.0)
        w_lo = np.clip(((lm - sc) / span).max(1), 0.0, 1.0)
        w = w_lo + (np.maximum(w_hi, w_lo) - w_lo) * np.asarray(p.fade, float)
        r = road_fade_level(w)
        col = (dark + (light - dark) * lm) / (dark + (light - dark) * r) / lift_gain() * road_sun_gain(P)[:, None]
        p.colour = np.c_[np.full(n, 255, np.uint8), np.clip(np.rint(255.0 * col), 1, 255).astype(np.uint8)]
        p.lm = np.c_[(0.5 + w * (n_tex - 1)) / n_tex, np.full(n, 0.5)]
        nv += n
    if band:
        log(rep, f"road shade fade: {len(band)} band pieces, {nv:,} vertices, {sum(len(p.tris) for p in band):,} triangles on the fading "
                 f"lightmap (half-width {_ROAD_FADE:g} of the sun map)")


DIFFUSE_ATLAS_MAX_SIDE = 512  # larger FM1 textures are not atlased
DIFFUSE_ATLAS_PAGE = 1024     # page side (smaller pages waste less on a tile's leftovers and stream in smaller pieces)
DIFFUSE_PAD = 4               # texels of edge copy round each diffuse texture in an atlas page (DXT blocks stay apart)


def encode_dxt1a(img):
    """Linear DXT1 blocks of an (h, w, 4) float 0-255 image with 1-bit alpha (alpha < 128 = transparent): opaque
    blocks as homespace_floor's 4-colour encoder writes them, blocks with a transparent texel in DXT1's 3-colour mode
    (c0 <= c1, index 3 transparent). Half the size of DXT5 for the alpha-tested atlas pages."""
    hf = _hf()
    h, w, _ = img.shape
    ph, pw = (h + 3) // 4 * 4, (w + 3) // 4 * 4
    if (ph, pw) != (h, w):
        img = np.pad(img, ((0, ph - h), (0, pw - w), (0, 0)), mode="edge")
    b = hf._blocks(img.astype(np.float64))                    # (n, 16, 4), encode_level's block order
    out = hf.encode_color_blocks(b[:, :, :3]).copy()
    nat = _track_native()
    if nat is not None and hf.xds._NATIVE is not None:
        want = None
        if nat.CHECK:
            want = out.copy()
            _encode_dxt1a_holes_py(b, want)
        if nat.encode_dxt1a_holes(b, out):
            if want is not None:
                nat.check("encode_dxt1a_holes", out, want)
            return out.tobytes()
    _encode_dxt1a_holes_py(b, out)
    return out.tobytes()


def _encode_dxt1a_holes_py(b, out):
    """encode_dxt1a's pass over the blocks with a hole (alpha < 128), into `out` (the reference of the C)."""
    holes = (b[:, :, 3] < 128)
    for i in np.nonzero(holes.any(1))[0]:
        px = b[i, :, :3]
        op = ~holes[i]
        if not op.any():
            out[i] = (0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF)       # c0 = c1 = 0: every texel index 3, transparent
            continue
        q = px[op]
        lo, hi = q.min(0), q.max(0)
        to565 = lambda c: (int(c[0]) * 31 // 255) << 11 | (int(c[1]) * 63 // 255) << 5 | (int(c[2]) * 31 // 255)
        c0, c1 = to565(lo), to565(hi)
        if c0 > c1:
            c0, c1 = c1, c0
        e0 = np.array([(c0 >> 11) * 255 / 31, (c0 >> 5 & 63) * 255 / 63, (c0 & 31) * 255 / 31])
        e1 = np.array([(c1 >> 11) * 255 / 31, (c1 >> 5 & 63) * 255 / 63, (c1 & 31) * 255 / 31])
        pal = np.stack([e0, e1, (e0 + e1) / 2])
        idx = np.abs(px[:, None, :] - pal[None, :, :]).sum(2).argmin(1)
        idx = np.where(holes[i], 3, idx)
        bits = sum(int(v) << (2 * k) for k, v in enumerate(idx))
        out[i] = (c0 & 0xFF, c0 >> 8, c1 & 0xFF, c1 >> 8, bits & 0xFF, bits >> 8 & 0xFF, bits >> 16 & 0xFF, bits >> 24 & 0xFF)


def build_diffuse_atlases(arc, groups, rep, sharp=None, sharp_px=None):
    """FM4 draws at most about 1,000 models a section and Tokyo's compact streets put 1,100-1,500
    objects within sight of most sections when every FM1 texture is an object of its own. So the textures that are
    never repeated (every piece's uv0 within 0..1) are packed per 300 m tile and template into atlas pages, and their
    pieces merge into one object per page and lightmap: regrouped under (template, ('datlas', tile, template, page),
    lightmap key, tile). Returns (groups, {page key: RGBA})."""
    sharp, sharp_px = sharp or {}, sharp_px or {}
    eps = 0.02
    inside = lambda ps: all(p.uv0.min() >= -eps and p.uv0.max() <= 1 + eps for p in ps)
    by = collections.defaultdict(dict)                       # (tile, template) -> {diffuse entry: None}
    # ("roadline" pieces, cfg "road_lines_receive", on the "alpha" pages: the paint's pictures as they were, once)
    for (tk, d, l, tile), pieces in packing_order(groups):
        # 1024-pixel textures stay objects of their own: 80 of them hold over a third of the atlased texels, and a page
        # streams whole wherever one of its pieces is listed
        if tile is not None and not isinstance(d, tuple) and inside(pieces) and max(texture_chain(arc.data(d))[1:3]) <= DIFFUSE_ATLAS_MAX_SIDE \
                and CROWD_STAND_TEX not in arc.entries[d]["name"] and l != TREE_LIGHT:   # far crowds stay objects of their own
            by[(tile, tk)][d] = None
    images, where, page1 = {}, {}, {}
    for (tile, tk), ents in by.items():
        ents = list(ents)
        imgs = []
        for e in ents:
            fmt, w, h, levels = texture_chain(arc.data(e))
            im = decode_dxt_np(levels[0], w, h, fmt)
            if tk not in ALPHA_TEMPLATES or fmt == "DXT1":
                im = im.copy()
                im[..., 3] = 255 if tk not in ALPHA_TEMPLATES else im[..., 3]
            imgs.append(im)
        # cfg "sharp_signs": a sign's tile at 2x (1.5x if that is over a page), a pad of twice the texels (the same bleed at the
        # same distance); pages stay as they are, there are more of them. Growing a page instead keeps every object's pieces
        # but costs 4 x the page for a few signs: 160 MB, sections over the 100 MB cap (first build of this). The page each
        # texture had at 1x is kept for the listing (sharp_peers)
        if any(e in sharp for e in ents):
            sizes1 = [((im.shape[1] + 2 * DIFFUSE_PAD + 3) // 4 * 4, (im.shape[0] + 2 * DIFFUSE_PAD + 3) // 4 * 4) for im in imgs]
            _s1, place1 = pack_atlas(sizes1, DIFFUSE_ATLAS_PAGE)
            for i, e in enumerate(ents):
                page1[(tile, tk, e)] = place1[i][0]
        pads = [DIFFUSE_PAD] * len(ents)
        for i, e in enumerate(ents):
            if e in sharp:
                imgs[i] = sharp_tile(sharp[e], tk in ALPHA_TEMPLATES, sharp_px.get(e, 0.0) >= SHARP_FULL_PX)
                pads[i] = 2 * DIFFUSE_PAD
        sizes = [((im.shape[1] + 2 * q + 3) // 4 * 4, (im.shape[0] + 2 * q + 3) // 4 * 4) for im, q in zip(imgs, pads)]
        pages, place = pack_atlas(sizes, DIFFUSE_ATLAS_PAGE)
        canvases = [np.zeros((s, s, 4), np.uint8) for s in pages]
        for i, (e, im) in enumerate(zip(ents, imgs)):
            pg, x, y = place[i]
            w4, h4 = sizes[i]
            pad = pads[i]
            padded = np.pad(im, ((pad, h4 - im.shape[0] - pad), (pad, w4 - im.shape[1] - pad), (0, 0)), mode="edge")
            canvases[pg][y:y + h4, x:x + w4] = padded
            s = pages[pg]
            where[(tile, tk, e)] = (pg, (x + pad) / s, (y + pad) / s, im.shape[1] / s, im.shape[0] / s)
        for pg, cv in enumerate(canvases):
            images[("datlas", tile, tk, pg)] = cv
    out = collections.OrderedDict()
    moved = 0
    mates, mate_box = collections.defaultdict(set), {}
    for (tk, d, l, tile), pieces in groups.items():
        tkb = "alpha" if tk == "roadline" else tk          # (packing_order)
        # (a texture is packed when one of its groups keeps within 0..1; a group of the same texture whose uv repeats keeps the
        # texture of its own: squeezed into the page, its uv clipped to the tile's edge drew one row of texels at the edge of the
        # page's empty black, flat black over the whole surface, the shop block and tower at Tokyo's turn 2, s5_r0_b's v up
        # to 19; 71 such pieces on 31 textures, 14,677 m2. The pages stay as they were)
        if (tile, tkb, d) not in where or not inside(pieces):
            out.setdefault((tk, d, l, tile), []).extend(pieces)
            continue
        pg, ox, oy, sx, sy = where[(tile, tkb, d)]
        if (tile, tkb, d) in page1:
            k = (tile, tkb, page1[(tile, tkb, d)], l)
            mates[k].update(getattr(p, "src", -1) for p in pieces)
            for p in pieces:
                pp = np.asarray(p.pos)
                lo, hi = mate_box.get(k, (pp.min(0), pp.max(0)))
                mate_box[k] = (np.minimum(lo, pp.min(0)), np.maximum(hi, pp.max(0)))
        for p in pieces:
            uv = np.clip(p.uv0, 0.0, 1.0)
            p.uv0 = np.c_[ox + uv[:, 0] * sx, oy + uv[:, 1] * sy]
        out.setdefault((tk, ("datlas", tile, tkb, pg), l, tile), []).extend(pieces)
        moved += 1
    kept = sum(1 for (tk, d, l, tile), ps in groups.items() if (tile, "alpha" if tk == "roadline" else tk, d) in where and not inside(ps))
    log(rep, f"diffuse atlases: {moved} groups' textures (never repeated: uv within 0..1) in {len(images)} pages, {kept} groups that "
             f"repeat a packed texture on their own copy; {len(groups)} -> {len(out)} groups; page sizes "
             f"{sorted(Counter(f'{v.shape[1]} x {v.shape[0]}' for v in images.values()).items())}")
    # (cfg "sharp_signs") FM1 mesh -> the meshes it shared an object with at 1x and that object's box: build_pvs goes on listing a
    # piece wherever those were seen, so packing the pages again takes almost no piece out of a section it was listed in (2.1 % of
    # the pairs of mesh and section left, s7_l2_sign, bldg_s4_l14_wendys, s6_l3 among them, when lists followed the new objects)
    peers = collections.defaultdict(lambda: [set(), None, None])
    for group, (lo, hi) in ((mates[k], mate_box[k]) for k in mates):
        group.discard(-1)
        for src in group:
            rec = peers[src]
            rec[0] |= group
            rec[1] = lo if rec[1] is None else np.minimum(rec[1], lo)
            rec[2] = hi if rec[2] is None else np.maximum(rec[2], hi)
    return out, images, peers


# -- the visibility file (FPVS version 27) ------------------------------------------------------------------
class PvsFile:
    """Every field of an FM4 .pvs (fm3track.Pvs's layout, all of it parsed): header, sections, texture slots,
    shader names, instances, models, the sky index lists, environment instances, the render-file stem, two bytes,
    strings, the section weights. to_bytes() writes it back (the donor round-trips byte for byte, `check`)."""

    def __init__(self, data):
        r = fm3track._Rd(data)
        self.magic, self.version, self.x = r.take("III")
        if self.magic != 0x46505653 or self.version != 27:
            raise ValueError(f"not an FPVS version 27 file ({self.version})")
        self.y, self.ribbon, self.half = r.take("IHH")
        self.sections = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
        n = r.take("I")
        self.slots = [struct.unpack_from(">IIffffI", data, r.o + 28 * k) for k in range(n)]
        r.o += 28 * n
        self.shaders = [r.string() for _ in range(r.take("I"))]
        n = r.take("I")
        self.instances = [data[r.o + 68 * i:r.o + 68 * (i + 1)] for i in range(n)]
        r.o += 68 * n
        self.models = []
        for _ in range(r.take("I")):
            tex, shd = r.vec("I"), r.vec("I")
            self.models.append((tex, shd, r.take("16f"), r.take("4f")))
        self.sky = [r.vec("H") for _ in range(3)]
        n = r.take("I")
        self.env_instances = [data[r.o + 68 * i:r.o + 68 * (i + 1)] for i in range(n)]
        r.o += 68 * n
        self.stem = r.string()
        self.two = data[r.o:r.o + 2]
        r.o += 2
        self.strings = [r.string() for _ in range(r.take("I"))]
        self.weights = [r.vec("H") for _ in range(r.take("I"))]
        if r.o != len(data):
            raise ValueError(f"PVS parse stopped at {r.o:#x} of {len(data):#x}")

    def to_bytes(self):
        o = bytearray(struct.pack(">IIIIHH", self.magic, self.version, self.x, self.y, self.ribbon, self.half))
        o += struct.pack(">I", len(self.sections))
        for a, b, c, d in self.sections:
            for fmt, v in (("H", a), ("H", b), ("I", c), ("B", d)):
                o += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
        o += struct.pack(">I", len(self.slots)) + b"".join(struct.pack(">IIffffI", *s) for s in self.slots)
        o += struct.pack(">I", len(self.shaders)) + b"".join(struct.pack(">I", len(s)) + s for s in self.shaders)
        o += struct.pack(">I", len(self.instances)) + b"".join(self.instances)
        o += struct.pack(">I", len(self.models))
        for tex, shd, mat, ext in self.models:
            o += struct.pack(f">I{len(tex)}I", len(tex), *tex) + struct.pack(f">I{len(shd)}I", len(shd), *shd)
            o += struct.pack(">16f4f", *mat, *ext)
        for v in self.sky:
            o += struct.pack(f">I{len(v)}H", len(v), *v)
        o += struct.pack(">I", len(self.env_instances)) + b"".join(self.env_instances)
        o += struct.pack(">I", len(self.stem)) + self.stem + self.two
        o += struct.pack(">I", len(self.strings)) + b"".join(struct.pack(">I", len(s)) + s for s in self.strings)
        o += struct.pack(">I", len(self.weights))
        for w in self.weights:
            o += struct.pack(f">I{len(w)}H", len(w), *w)
        return bytes(o)


INST_MOVING = 0x8000      # instance flags (record +4): FM4's animated / moving instances


def inst_model(rec):
    return struct.unpack_from(">H", rec, 0)[0]


def set_inst(rec, model, dist=None):
    """An instance record with its model number (and its three draw distances, half floats, when given)."""
    r = bytearray(rec)
    struct.pack_into(">H", r, 0, model)
    if dist is not None:
        h = np.array([dist] * 3, np.float16).astype(">f2").tobytes()
        r[32:38] = h
    return bytes(r)


def place_records(rec, model, R, pos, lo=None, hi=None):
    """Placed instance records ((n, 68) uint8: `rec` with each model, position and 3 x 3; place_records_py) and, with the
    models' boxes lo / hi (n x 3, render frame), each placement's world box ((n, 6) render frame: place_boxes_py), or
    None for the box. In C (fm4track_place_insts: the same bytes)."""
    nat = _track_native()
    if nat is not None:
        got = nat.place_insts(rec, model, R, pos, lo, hi)
        if got is not None:
            if nat.CHECK:
                nat.check("place_insts", got[0], place_records_py(rec, model, R, pos))
                if lo is not None:
                    nat.check("place_insts boxes", got[1], place_boxes_py(R, pos, lo, hi))
            return got
    return place_records_py(rec, model, R, pos), (None if lo is None else place_boxes_py(R, pos, lo, hi))


def place_records_py(rec, model, R, pos):
    """place_records' records in numpy (the reference of the C): the 68-byte record `rec` once a placement, its model
    (u16 at +0), position (f32 at +38) and 3 x 3 (R row-major, halves at +50) in FM4's instance frame (z = +AI y: the game
    draws a model vertex v at flip_z(R v + pos); FM4's own placed records)."""
    n = len(model)
    out = np.tile(np.frombuffer(bytes(rec), np.uint8), (n, 1))
    out[:, 0:2] = np.asarray(model).astype(">u2").view(np.uint8).reshape(n, 2)
    out[:, 38:50] = np.asarray(pos, np.float64).reshape(n, 3).astype(">f4").view(np.uint8).reshape(n, 12)
    out[:, 50:68] = np.asarray(R, np.float64).reshape(n, 9).astype(">f2").view(np.uint8).reshape(n, 18)
    return out


def place_boxes_py(R, pos, lo, hi):
    """Each placement's world box in the render frame ((n, 6): min, max) of its model's box lo / hi: the centre through R
    plus pos, z negated, the half size by |R| (sums left to right: the C's order)."""
    R = np.asarray(R, np.float64).reshape(-1, 9)
    pos = np.asarray(pos, np.float64).reshape(-1, 3)
    lo, hi = np.asarray(lo, np.float64).reshape(-1, 3), np.asarray(hi, np.float64).reshape(-1, 3)
    c, h = (lo + hi) / 2, (hi - lo) / 2
    w = np.stack([R[:, 3 * i] * c[:, 0] + R[:, 3 * i + 1] * c[:, 1] + R[:, 3 * i + 2] * c[:, 2] + pos[:, i]
                  for i in range(3)], 1)
    wh = np.stack([np.abs(R[:, 3 * i]) * h[:, 0] + np.abs(R[:, 3 * i + 1]) * h[:, 1] + np.abs(R[:, 3 * i + 2]) * h[:, 2]
                   for i in range(3)], 1)
    w[:, 2] = -w[:, 2]
    return np.concatenate([w - wh, w + wh], 1)


class Donor:
    """The FM4 environment FM1's track borrows its effects, sky, resident textures and templates from."""

    def __init__(self, env, ribbon):
        self.env = env
        self.media = ci(fm3track.FM4_MEDIA, "tracks", env)
        self.zip = FZip(ci(self.media, "bin.zip"))
        self.names = {i.filename.lower(): i for i in self.zip.infos()}
        self.pvs_bytes = ci(self.media, f"Ribbon_{ribbon:02d}", f"{env.lower()}_{ribbon:02d}.pvs").read_bytes()
        self.pvs = PvsFile(self.pvs_bytes)
        self.inst_of = {}
        for i, rec in enumerate(self.pvs.instances):
            self.inst_of.setdefault(inst_model(rec), i)

    def content_key(self):
        """A hash of the donor's files (its .pvs and every bin.zip entry's CRC and size), for cache keys."""
        h = hashlib.sha1(self.pvs_bytes)
        for i in sorted(self.zip.infos(), key=lambda i: i.filename.lower()):
            h.update(f"{i.filename}|{i.CRC}|{i.file_size};".encode())
        return h.hexdigest()[:16]

    def has(self, name):
        return name.lower() in self.names

    def read(self, name):
        return self.zip.read(self.names[name.lower()], check=False)

    def obj_name(self, model):
        return f"{self.env}out.{model:05d}.rmb.bin"

    def obj(self, model):
        return self.read(self.obj_name(model))

    def template(self, key):
        spec = TEMPLATES[key]
        m = spec["model"]
        return Template(key, self.obj(m), self.pvs.instances[self.inst_of[m]], self.pvs.models[m])

    def texture_files(self, tid):
        """{zip name: bytes} of one of the donor's textures (a streamed .bix pair or a CAFF single .bin)."""
        out = {}
        for ext in (".bix", "_b.bix", ".bin"):
            n = f"_0x{tid:08x}{ext}"
            if self.has(n):
                out[self.names[n.lower()].filename] = self.read(n)
        return out

    def slot_means(self, cache):
        """{slot index: mean RGB} of the donor's streamed kind-4 / kind-12 textures (their small resident copies
        are the same picture), cached in `cache` (a .json in the stage folder)."""
        if cache.is_file():
            try:
                return {int(k): v for k, v in json.loads(cache.read_text()).items()}
            except ValueError:          # (cut short: made again)
                pass
        hf = _hf()
        out = {}
        for k, s in enumerate(self.pvs.slots):
            if s[6] not in (4, 12) or not self.has(f"_0x{s[0]:08x}.bix"):
                continue
            t = hf.read_bix_bytes(self.read(f"_0x{s[0]:08x}.bix"), self.read(f"_0x{s[0]:08x}_b.bix"))
            if t["format"] not in (18, 20):
                continue
            try:
                lv = hf.bix_levels(t)
            except Exception:
                continue
            w, h, lin = next(((w, h, lin) for w, h, lin in lv if max(w, h) <= 8), lv[-1])
            img = hf.decode_level(t["format"], w, h, lin)
            out[k] = [float(x) for x in img[..., :3].reshape(-1, 3).mean(0)]
        cache.parent.mkdir(parents=True, exist_ok=True)
        tmp = cache.with_name(f"{cache.name}.{os.getpid()}.tmp")
        tmp.write_text(json.dumps(out))
        os.replace(tmp, cache)
        return out


# -- textures of the scene -------------------------------------------------------------------------------------
def picture_contrast(image):
    """The RMS deviation (0-255) of a picture's colours from their mean at the resident copies' size (box-reduced
    until its longer side is 32 at most): how busy its stand-in tile may be (TextureSet._resident `contrast`)."""
    a = np.asarray(image, np.float64)[..., :3]
    f = max(1, max(a.shape[:2]) // 32)
    if f > 1:
        fh, fw = min(f, a.shape[0]), min(f, a.shape[1])
        h, w = a.shape[0] // fh * fh, a.shape[1] // fw * fw
        a = a[:h, :w].reshape(h // fh, fh, w // fw, fw, 3).mean((1, 3))
    a = a.reshape(-1, 3)
    return float(np.sqrt(((a - a.mean(0)) ** 2).mean()))


class TextureSet:
    """FM1's textures the objects use, as FM4 streamed textures: id, BIX1 pair, size, the slot to add."""

    def __init__(self, arc, donor, means, rep, first_id=FIRST_TEXTURE_ID):
        self.arc, self.donor, self.rep = arc, donor, rep
        self.means = means
        self.by_key = OrderedDict()          # (entry or 'white' / 'grey', role) -> info
        self.next_id = first_id
        self.free_ids = []                   # ids of textures nothing draws any more (build_scene), used first
        self.leaf_sheets = set()             # FM1 entries made by tree_sheet_levels (cfg "tree_instances")
        self.sharp = {}                      # FM1 entries drawn at twice the size (cfg "sharp_signs"): their pictures
        self.fallback = {4: [k for k, v in means.items() if donor.pvs.slots[k][6] == 4],
                         12: [k for k, v in means.items() if donor.pvs.slots[k][6] == 12]}
        self.stats = Counter()

    def _resident(self, kind, mean, cover=None, contrast=None):
        """The donor slot whose resident copy stands in until the streamed texture is in: the nearest mean colour.
        `cover` (an alpha-tested texture's share of texels passing the test, when the builder set
        `alpha_cover`): the donor's alpha-tested tiles nearest in that share first, so the stand-in
        neither tests away nor draws a block. `contrast` (picture_contrast of the texture, when the
        builder set `tile_contrast` {donor slot: its tile's}, `contrast_k` and `chroma_k`): the tile
        nearest in brightness and - `chroma_k` times - in hue, a tile busier than the picture counting
        its extra contrast `contrast_k` times a step of brightness, so a plain picture stands in as a
        plain tile of about its colour and not as another picture (no FM1 / FM3 port sets it)."""
        cands = self.fallback[kind]
        ac = getattr(self, "alpha_cover", None)
        if cover is not None and ac:
            near = [c for c in cands if 0.15 <= ac.get(c, -1.0) <= 0.9]
            if near:
                k = min(near, key=lambda c: (sum((a - b) ** 2 for a, b in zip(self.means[c], mean)) / (3 * 255.0 ** 2)
                                             + 4.0 * (ac[c] - cover) ** 2, c))
                s = self.donor.pvs.slots[k]
                self.stats["alpha-tested stand-ins by cover"] += 1
                return s[1], s[2:6]
        tc = getattr(self, "tile_contrast", None)
        if contrast is not None and tc and kind == 4:
            ck, cw = float(getattr(self, "contrast_k", 1.0)), float(getattr(self, "chroma_k", 1.0))

            def ycc(c):
                y = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]
                return y, 0.564 * (c[2] - y), 0.713 * (c[0] - y)
            my = ycc(mean)

            def cost(c):
                # (a step of hue counts `chroma_k` times a step of brightness: by plain RGB distance a dark grey
                # roof took a dark green tile, a blue wall a grey one)
                ty = ycc(self.means[c])
                return ((ty[0] - my[0]) ** 2 + cw * ((ty[1] - my[1]) ** 2 + (ty[2] - my[2]) ** 2)
                        + (ck * max(0.0, tc.get(c, 255.0) - contrast)) ** 2, c)
            k = min(cands, key=cost)
            s = self.donor.pvs.slots[k]
            self.stats["stand-ins no busier than their picture"] += 1
            if tc.get(k, 255.0) <= max(contrast, 12.0):
                self.stats["... a plain tile (contrast 12 at most, or the picture's own)"] += 1
            return s[1], s[2:6]
        k = min(cands, key=lambda c: sum((a - b) ** 2 for a, b in zip(self.means[c], mean)))
        s = self.donor.pvs.slots[k]
        return s[1], s[2:6]

    def get(self, ent, role, keep_alpha, image=None, cover=None):
        """The texture of FM1 entry `ent` (or 'white' / 'grey', or an atlas page key with its RGBA `image`) as `role`
        ('diffuse' / 'lightmap'). `cover`: the texels the pieces' uv triangles use (texture_cover); the rest of an
        opaque sheet is filled from them (fill_unused) and its mips made again."""
        key = (ent, role, keep_alpha)
        if key in self.by_key:
            return self.by_key[key]
        if image is None and role == "diffuse" and isinstance(ent, int) and ent in self.sharp:
            image = sharp_image(self.sharp[ent], keep_alpha)
            cover = None
            self.stats["sharp signs drawn as textures of their own"] += 1
        if image is None and cover is not None and not keep_alpha and role == "diffuse" and isinstance(ent, int):
            r = texture_chain(self.arc.data(ent))
            if r is not None and r[0] in ("DXT1", "DXT5") and (~cover).mean() > 0.03:
                image = decode_dxt_np(r[3][0], r[1], r[2], r[0]).astype(np.float64)
                if cover.shape != image.shape[:2]:
                    cover = None
                if cover is not None:
                    image = fill_unused(image, cover)
                    self.stats["sheets with their unused texels filled (no bleed at piece edges)"] += 1
                else:
                    image = None
        if image is not None and cover is not None and isinstance(ent, tuple) and not keep_alpha \
                and cover.shape == image.shape[:2]:
            image = fill_unused(np.asarray(image, np.float64), cover)
        if image is not None:
            h, w = image.shape[:2]
            fmt = "DXT1"
            # alpha-tested pages: DXT1 with 1-bit alpha (half of DXT5's size; the alpha test needs no more)
            levels = _memo("encode", [_encode_image], lambda: _encode_image(image, keep_alpha),
                           data_key=_bytes_key(image, keep_alpha, _code_hash(_hf().__file__)))
            mean = image[..., :3].reshape(-1, 3).mean(0)
            if isinstance(ent, tuple) and ent[0] == "anim":
                name = f"(the animated sign {ent[1]}'s frames)"
                self.stats["animated signs' frame sheets"] += 1
            elif isinstance(ent, tuple):
                name = f"(atlas page {ent[1:]})"
                self.stats["diffuse atlas pages" if ent[0] == "datlas" else "lightmap atlas pages"] += 1
            else:
                name = self.arc.entries[ent]["name"]
        elif isinstance(ent, tuple) and ent[0] == "solid":
            rgb = ent[1:]
            fmt, w, h, levels = "DXT1", MIN_LONG, MIN_SIDE, solid_levels(MIN_LONG, MIN_SIDE, rgb)
            mean = rgb
            name = f"(a solid colour {rgb})"
        elif ent in ("white", "grey"):
            rgb = (255, 255, 255) if ent == "white" else GREY_LIGHTMAP
            fmt, w, h, levels = "DXT1", MIN_LONG, MIN_SIDE, solid_levels(MIN_LONG, MIN_SIDE, rgb)
            mean = rgb
            name = f"(a {ent} lightmap)"
        elif ent == SIGN_LIGHT:
            fmt, w, h = "DXT1", MIN_LONG, MIN_SIDE
            levels = sign_light_levels(self.sign_cfg, w, h)
            mean = np.mean(sign_light_colours(self.sign_cfg)[:SIGN_LEVELS], axis=0) * 255
            name = "(the sign lightmap)"
        else:
            r = texture_chain(self.arc.data(ent))
            if r is None:
                raise ValueError(f"{self.arc.entries[ent]['name']}: not a DXT chain")
            fmt, w, h, levels = r
            if ent in self.leaf_sheets:
                levels = _memo("treesheet", [tree_sheet_levels], lambda: tree_sheet_levels(fmt, w, h, levels),
                               data_key=_bytes_key(fmt, w, h, [bytes(x) for x in levels], _code_hash(_hf().__file__)))
            mean = level_mean(fmt, w, h, levels)
            name = self.arc.entries[ent]["name"]
            if fmt == "DXT5" and not keep_alpha:
                levels = [dxt5_to_dxt1(x) for x in levels]
                fmt = "DXT1"
                self.stats["DXT5 without a used alpha -> DXT1"] += 1
        w2, h2 = safe_size(w, h)
        if (w2, h2) != (w, h):
            # cfg "cutout_alpha": a DXT1 drawn alpha-tested keeps its see-through texels through the resample
            cut = keep_alpha and role == "diffuse" and bool((getattr(self, "sign_cfg", None) or {}).get("cutout_alpha"))
            fmt, levels = resample_levels(fmt, w, h, levels, w2, h2, alpha=(fmt == "DXT5"), cutout=cut)
            self.stats[f"resampled up to a streamed size FM4 uses ({MIN_SIDE} / {MIN_LONG})"] += 1
            w, h = w2, h2
        bix, bixb = _memo("bix", [bix_pair], lambda: bix_pair(fmt, w, h, levels),
                          data_key=_bytes_key(fmt, w, h, levels, _code_hash(_hf().__file__)))
        if self.free_ids:
            tid = self.free_ids.pop(0)
        else:
            tid = self.next_id
            self.next_id += 1
        kind = 12 if role == "lightmap" else 4
        cover = None
        if keep_alpha and kind == 4 and getattr(self, "alpha_cover", None) and image is not None \
                and np.asarray(image).shape[-1] == 4:
            cover = float((np.asarray(image)[..., 3] >= 128).mean())
        contrast = None
        if kind == 4 and getattr(self, "tile_contrast", None):
            contrast = picture_contrast(image) if image is not None else \
                (0.0 if isinstance(ent, tuple) and ent[0] == "solid" else None)
        res, uv = self._resident(kind, mean, cover, contrast) if contrast is not None else \
            self._resident(kind, mean, cover)
        info = {"id": tid, "fmt": fmt, "w": w, "h": h, "bytes": len(bix) + len(bixb), "kind": kind, "name": name,
                "files": {f"_0x{tid:08x}.bix": bix, f"_0x{tid:08x}_B.bix": bixb},
                "slot": (tid, res, *(uv if kind == 12 else (1.0, 1.0, 0.0, 0.0)), kind)}
        self.by_key[key] = info
        self.stats[f"{role} {fmt}"] += 1
        return info

    def sky(self, image, donor_slot, key=("sky",), dither=False):
        """A generated sky-dome picture (RGBA) as a streamed texture in place of the donor dome's resident-only one;
        until it is in, the dome draws the donor's own resident sky (`donor_slot`). `key`: another look's sky (cfg "look2").
        `dither` (cfg "sky" "dxt_dither"): every level by encode_dxt1_dither, for a dark sky."""
        hf = _hf()
        h, w = image.shape[:2]
        enc = encode_dxt1_dither if dither else (lambda lv: hf.encode_level(18, lv))
        levels = [enc(lv) for lv in hf.mip_chain(image.astype(np.float64), max(w, h).bit_length())]
        bix, bixb = bix_pair("DXT1", w, h, levels)
        tid = self.next_id
        self.next_id += 1
        info = {"id": tid, "fmt": "DXT1", "w": w, "h": h, "bytes": len(bix) + len(bixb), "kind": 4,
                "name": "(the dusk sky)", "files": {f"_0x{tid:08x}.bix": bix, f"_0x{tid:08x}_B.bix": bixb},
                "slot": (tid, self.donor.pvs.slots[donor_slot][1], 1.0, 1.0, 0.0, 0.0, 4)}
        self.by_key[key] = info
        self.stats["generated sky"] += 1
        return info

    def solid(self, rgb):
        """A solid-colour lightmap (a look's stand-in for a lightmap, look_lightmaps)."""
        return self.get(("solid",) + tuple(int(v) for v in rgb), "lightmap", keep_alpha=False)

    def image(self, key, image):
        """A lightmap made from an RGBA float picture under `key` (a look's own lightmap, look_lightmaps)."""
        return self.get(key, "lightmap", keep_alpha=False, image=image)


# -- texture sheets: unused texels ----------------------------------------------------------------------------
# FM1's texture sheets leave unused areas white; a piece's uv running along such an area's edge drew a light
# line at the lower mips and at the bilinear edge - the light "seams" down building edges (bldg_s5_r5 behind
# the glass-pyramid grandstand, uv v 0.987 beside its sheet's white block). The unused texels of an opaque
# sheet are filled from the used ones before the mips are made again (texture_cover, fill_unused).
def texture_cover(pieces, w, h, wrap=True):
    """Bool (h, w): the texels the pieces' uv0 triangles cover (uv in texture units, wrapped into 0..1 when the
    triangle lies within one repeat), grown by 2 texels."""
    m = np.zeros((h, w), bool)
    for p in pieces:
        if p.uv0 is None or not len(p.tris):
            continue
        T = np.asarray(p.tris)
        uv = p.uv0[T]                                       # (tris, 3, 2)
        base = np.floor(uv.min(1))
        span = uv.max(1) - uv.min(1)
        full = (span >= 1.0).any(1)
        if full.any():
            return np.ones((h, w), bool)                    # a triangle spans a whole repeat: everything is used
        uv = uv - base[:, None, :]
        px = uv * [w, h]
        for t in px:
            x0, y0 = np.floor(t.min(0)).astype(int) - 2
            x1, y1 = np.ceil(t.max(0)).astype(int) + 2
            xs, ys = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
            P = np.c_[xs.ravel() + 0.5, ys.ravel() + 0.5]
            a, b, c = t
            v0, v1 = b - a, c - a
            den = v0[0] * v1[1] - v0[1] * v1[0]
            if abs(den) < 1e-12:
                continue
            q = P - a
            u = (q[:, 0] * v1[1] - q[:, 1] * v1[0]) / den
            v = (v0[0] * q[:, 1] - v0[1] * q[:, 0]) / den
            pad = 2.5 / max(np.linalg.norm(v0), np.linalg.norm(v1), 1e-6)
            inside = (u >= -pad) & (v >= -pad) & (u + v <= 1 + pad)
            xi, yi = xs.ravel()[inside] % w, ys.ravel()[inside] % h
            m[yi, xi] = True
    return m


def fill_unused(img, cover, rounds=256):
    """RGBA float (h, w, 4) with the texels outside `cover` filled from the covered ones (outward, round by round;
    whatever is left gets the covered mean). In C when the library is there (the same values)."""
    nat = _track_native()
    if nat is not None:
        out = nat.fill_unused(img, cover, rounds)
        if out is not None:
            if nat.CHECK:
                nat.check("fill_unused", out, fill_unused_py(img, cover, rounds))
            return out
    return fill_unused_py(img, cover, rounds)


def fill_unused_py(img, cover, rounds=256):
    """fill_unused in numpy (the reference of the C)."""
    out = img.copy()
    have = cover.copy()
    if not have.any():
        return out
    for _ in range(rounds):
        if have.all():
            break
        acc = np.zeros_like(out)
        n = np.zeros(have.shape)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            hv = np.roll(np.roll(have, dy, 0), dx, 1)
            acc += np.roll(np.roll(out * have[..., None], dy, 0), dx, 1)
            n += hv
        grow = ~have & (n > 0)
        out[grow] = acc[grow] / n[grow][:, None]
        have = have | grow
    out[~have] = img[cover].mean(0)
    return out


# -- FM1's animated signs ----------------------------------------------------------------------------------------
# FM1 moves 22 signs by a texture-matrix track per mesh (fm1anim.py). FM4's effect for a moving
# picture, anim_diff_filmstripuv_glow_1, runs by itself from its material's two pixel constants [V: its microcode, and
# Motegi's Panasonic sheet, 5 x 7 pictures with c360_0.z 0.1, c360_0.w 5, c360_1.x 0.5, c360_1.y 7]:
#     col = floor(fmod((TimeGain.x + c360_0.y) / (c360_0.z * c360_0.w), 1) * c360_0.w)
#     row = floor(fmod((TimeGain.x + c360_0.y) / (c360_1.x * c360_1.y), 1) * c360_1.y)
#     uv  = (mesh uv + (col, row)) / (c360_0.w, c360_1.y);  colour = texture * (1 + alpha * c360_0.x) * lightmap light
# c360_1.z is its sun highlight's level, c360_1.w the highlight's power; TimeGain.x is seconds (Alps' race clock digits step
# at 1, 10, 60 ... s on it). A negative step time runs the steps backwards (fmod keeps the sign). So:
#   ("window", cols, rows, sign): the sign's own texture; the mesh's uv is FM1's first key times (cols, rows), so a step
#       moves the window 1 / cols (1 / rows) of the texture - a filmstrip of FM1's own sheet, or, with many steps, a scroll
#       (the diffuse sampler wraps, its fetch constant's clamp fields are 0, so the uv may run past the sheet).
#   ("bake", cell w, cell h, cols, rows): for the tracks a fixed step cannot follow (holds, jumps, a tint, a 180-degree
#       turn, uneven key times): every step of the loop sampled from FM1's texture through FM1's key track into a sheet
#       of its own. Cells are powers of two so a sheet is a power of two and its cells stay on DXT blocks. The steps are
#       chosen to move a sign about one FM1 texel at a time.
ANIM_SIGNS = {
    # flip-books FM1's sheet does as it is
    "s4_r27_signs_anim2": ("window", 4, 1, 1),         # 4 colour rings, 0.25 s each
    "s4_r33_signs_anim": ("window", 2, 1, 1),          # red lamp dots, 2 states 0.5 s each; the mesh's uv tiles
    "s4_l27_wind_anim1": ("window", 2, 1, 1),          # 2 states, 1 s each
    # whole-texture scrolls (2 steps a texel of FM1's 32-pixel textures, a texel a step of l16's 256)
    "s4_l16_sign_anim2": ("window", 1, 256, 1),        # v, one texture in 4 s
    "s4_r24_signs_anim": ("window", 64, 1, 1),         # u, one texture in 0.8 s, tiled 10 times
    "s4_r36_signs_anim": ("window", 64, 1, -1),        # u backwards, one texture in 1.5 s
    # flip-books with uneven key times
    "s4_r38_signs_anim": ("bake", 16, 32, 32, 8),      # Epson: 64 frames 0.3125 s, then 1 s flashes; 26.5 s in 256 steps
    "s4_r1_signs_anim1": ("bake", 32, 64, 8, 2),       # coloured lines, 5 s in 16 steps
    "s4_r1_signs_anim2": ("bake", 64, 64, 4, 4),       # Isetan, 4 s + 1 s in 16 steps
    "s4_l16_sign_anim1": ("bake", 128, 128, 2, 1),     # "ad hoc": on 1 s, off 1 s
    "s4_r26_sign_anim": ("bake", 64, 64, 2, 1),        # small windows of an 8-pixel-wide sheet, 0.25 s each
    # scrolls that hold or jump
    "s4_r13_signs_anim1": ("bake", 32, 32, 16, 8),
    "s4_r20_signs_anim": ("bake", 32, 16, 16, 8),
    "s4_r25_signs_anim": ("bake", 32, 16, 16, 8),
    "s4_r22_signs_anim": ("bake", 8, 32, 16, 8),
    "s4_r33_signtop_anim2": ("bake", 8, 32, 32, 8),
    "s4_r33_signtop_anim1": ("bake", 32, 16, 16, 16),
    "s4_r27_signs_anim1": ("bake", 16, 8, 16, 8),
    "s4_r16_signs_anim": ("bake", 32, 8, 16, 16),      # with FM1's tint
    # sweeps: a jump, a zoom, a 180-degree turn
    "s4_r2_b_signs_anim1": ("bake", 64, 16, 16, 16),
    "s4_l27_sign_anim1": ("bake", 32, 32, 16, 8),
    "s4_l27_sign_anim2": ("bake", 32, 32, 16, 8),
}
ANIM_GLOW = 0.0            # c360_0.x: 0 = FM1's texture x the lightmap light, what the signs drew as still (diff_1, white)
ANIM_SHINE = 40.0          # c360_1.w, the highlight's power (its level c360_1.z is 0: signs without a sun highlight)


# -- FM1's lit signs ---------------------------------------------------------------------------------------------
# FM1 draws its Glow classes (15, 23) unlit; through FM4's lightmap term they took the dusk LightColor, so FM1's neutral
# grey read cream and cyan read teal (cfg "sign_glow"). All of FM4's effects used here colour a
# texel as
#     texel x gain x lerp(DarkColor, LightColor, lightmap)
# per channel [V: their microcode; diff_1 and diff_opac_2: gain c360_0.z, the filmstrip: 1 + alpha x c360_0.x]. So a
# constant lightmap, per channel the inverse of that lerp, cancels the tint, and the gain sets the brightness: a sign's
# factor is neutral at any level with no change to the effects, the road, the sky or the bloom settings. The lightmap is one
# texture of SIGN_COLUMNS solid columns and a mesh's lightmap uv picks its column; a constant uv has no derivatives,
# so it reads the base level at any distance.
# A sign's factor: SIGN_GLOW, less for a pale panel: SIGN_PANEL / its mean linear luminance, not under SIGN_FLOOR. FM4's bloom
# takes exposed luminance over bloomCutoff (2.25 on an exposure of about 3 here), and display white is exposure x colour = 1,
# so a large pale panel at the full factor would go white and halo; a small lit part on a dark sign may.
# SIGN_GLOW is the one to tune: the dusk tint was about 1.3 in luminance, FM1's own texel on screen is about 0.4; the
# clip budget and the looks tried are in that section. Tokyo's bloomCutoff is in its settings_override.
# A mean misses white letters on a dark or red sign (F10 31516, s5_l14_1fsigns3 at 2.5: mean 0.07, the letters lost in their
# own bloom), so a still sign is also limited to SIGN_WHITE / its white peak: the 95th percentile of its smallest channel,
# which coloured parts do not reach. The moving signs have no such limit.
SIGN_GLOW = 2.5
SIGN_PANEL = 0.3
SIGN_WHITE = 0.42
SIGN_FLOOR = 1.0
# class 15 meshes that stay as they were (the white lightmap and the dusk tint, in objects of their own or in the last
# column): the skyline, tunnel and subway lamps, footbridge lamps, all deferred with the lit windows
SIGN_PRINTED = r"background__bk_tokyo[125]$|subwaylights|bridgepedlights"
# race dressing FM1 only happens to draw unlit, printed boards: neutral at this factor, which stays under the bloom cutoff
# (with the dusk tint at bloomCutoff 1.2 their white arrows and digits haloed and "50" went hazy; at factor 3 F10 41721's
# board bloomed to a white blob)
SIGN_BOARD_TEX = r"racedeco__"
SIGN_BOARD = 0.75
SIGN_LIGHT = ("signlight",)
SIGN_COLUMNS = 16          # 14 neutral levels from SIGN_FLOOR to SIGN_GLOW, then the boards, the last column the dusk tint
SIGN_LEVELS, SIGN_BOARD_COL, SIGN_DUSK_COL = 14, 14, 15
SIGN_TOP = 0.8             # the lerp's value at SIGN_GLOW (under the smallest LightColor channel, 0.82), gain = SIGN_GLOW / SIGN_TOP


def _gamma_inverse(x):
    """The texel that FM4's gamma fetch (both samplers' sign fields are 3, Xenos' piecewise curve) reads as linear x
    [V, a capture's lightmap replaced by solid colours]."""
    return 4 * x if x < 0.0625 else 2 * (x + 0.0625) if x < 0.125 else x + 0.25 if x < 0.5 else (x + 1) / 2


def _gamma_read(v):
    """Linear values of texels 0-1 through FM4's gamma fetch."""
    return np.select([v < 0.25, v < 0.375, v < 0.75], [v / 4, v / 2 - 0.0625, v - 0.25], 2 * v - 1)


def sign_gain():
    return SIGN_GLOW / SIGN_TOP


def sign_factors():
    """The factor of each neutral column (geometric, SIGN_FLOOR to SIGN_GLOW)."""
    return [SIGN_FLOOR * (SIGN_GLOW / SIGN_FLOOR) ** (k / (SIGN_LEVELS - 1)) for k in range(SIGN_LEVELS)]


def sign_column_uv(col):
    return ((col + 0.5) / SIGN_COLUMNS, 0.5)


def sign_column(lum, white=0.0):
    """The column of a sign of mean linear luminance `lum` and white peak `white`: the highest factor not over its limits."""
    want = max(SIGN_FLOOR, min(SIGN_GLOW, SIGN_PANEL / max(lum, 1e-6), SIGN_WHITE / max(white, 1e-6)))
    return max(k for k, f in enumerate(sign_factors()) if k == 0 or f <= want * 1.0001)


def sign_light_colours(cfg):
    """{column: texel rgb 0-1} of the sign lightmap: lightmap values whose lerp gives the factor / gain, per channel."""
    so = cfg["settings_override"]
    light = np.array([float(so["LightColor"][c]) for c in "rgb"])
    dark = np.array([float(so["DarkColor"][c]) for c in "rgb"])
    out = []
    for f in sign_factors() + [SIGN_BOARD, None]:
        target = light / sign_gain() if f is None else np.full(3, f / sign_gain())
        out.append([_gamma_inverse(float(x)) for x in np.clip((target - dark) / (light - dark), 0.0, 1.0)])
    return out


def _dxt1_solid(rgb):
    """The DXT1 block nearest a colour 0-1, in the thirds of a step its interpolated colours reach (565 alone is up to 7 %
    off a low column): (colour 0, colour 1, indices)."""
    def pair(v, top):
        x = v * top
        a = int(math.floor(x))
        third = int(round((x - a) * 3))
        if third == 3:
            a, third = a + 1, 0
        a = min(a, top)
        return {0: (a, a), 1: (a, min(a + 1, top)), 2: (min(a + 1, top), a)}[third]
    (r0, r1), (g0, g1), (b0, b1) = pair(rgb[0], 31), pair(rgb[1], 63), pair(rgb[2], 31)
    c0, c1 = r0 << 11 | g0 << 5 | b0, r1 << 11 | g1 << 5 | b1
    # every texel 2/3 c0 + 1/3 c1, FM4's four-colour mode needs c0 > c1: swapped, the same colour is index 3
    if c0 == c1:
        return c0, c1, 0x00000000
    return (c0, c1, 0xAAAAAAAA) if c0 > c1 else (c1, c0, 0xFFFFFFFF)


def sign_light_levels(cfg, w, h):
    """Linear DXT1 levels of the sign lightmap: solid columns down its width; each 4 x 4 block of a level takes the column
    at its centre (FM4 reads only the base level here, the lower ones matter while it streams)."""
    cols = sign_light_colours(cfg)
    out, lw, lh = [], w, h
    while True:
        bw, bh = max(1, (lw + 3) // 4), max(1, (lh + 3) // 4)
        row = bytearray()
        for bx in range(bw):
            c0, c1, idx = _dxt1_solid(cols[min(SIGN_COLUMNS - 1, int((bx + 0.5) / bw * SIGN_COLUMNS))])
            row += struct.pack("<HHI", c0, c1, idx)
        out.append(bytes(row) * bh)
        if lw == 1 and lh == 1:
            return out
        lw, lh = max(1, lw // 2), max(1, lh // 2)


def _sign_levels(img, uv, tris, pos, alpha_cut):
    """(mean linear luminance, white peak) of FM1 texture `img` over a mesh's faces, by surface area (the used part of a sheet
    only; of an alpha-cut mesh its solid texels)."""
    tri = np.array(tris)
    p = np.asarray(pos)
    area = np.linalg.norm(np.cross(p[tri[:, 1]] - p[tri[:, 0]], p[tri[:, 2]] - p[tri[:, 0]]), axis=1)
    if area.sum() <= 0:
        return 0.0, 0.0
    rng = np.random.default_rng(188)
    k = rng.choice(len(tri), 4000, p=area / area.sum())
    a, b = rng.random(4000), rng.random(4000)
    f = a + b > 1
    a[f], b[f] = 1 - a[f], 1 - b[f]
    q = uv[tri[k, 0]] * (1 - a - b)[:, None] + uv[tri[k, 1]] * a[:, None] + uv[tri[k, 2]] * b[:, None]
    h, w = img.shape[:2]
    s = img[(np.mod(q[:, 1], 1.0) * h).astype(int) % h, (np.mod(q[:, 0], 1.0) * w).astype(int) % w]
    if alpha_cut:
        s = s[s[:, 3] >= 128]
    if not len(s):
        return 0.0, 0.0
    rgb = _gamma_read(s[:, :3] / 255.0)
    return float((rgb @ np.array([0.2125, 0.7154, 0.0721])).mean()), float(np.percentile(rgb.min(axis=1), 95))


def sign_columns(arc, meshes):
    """{FM1 mesh index: its column of the sign lightmap} of FM1's class 15 meshes that glow (not SIGN_PRINTED), each by
    its own texture."""
    out = {}
    for m in meshes:
        if (m.material & 0xFF) != 15 or m.diffuse is None or skip_reason(arc, m) or m.length not in (24, 28):
            continue
        if re.search(SIGN_BOARD_TEX, arc.entries[m.diffuse]["name"]):
            out[m.index] = SIGN_BOARD_COL
            continue
        if re.search(SIGN_PRINTED, arc.entries[m.diffuse]["name"]):
            continue
        if re.search(TUNNEL_LAMP_TEX, arc.entries[m.diffuse]["name"]):
            out[m.index] = SIGN_LEVELS - 1            # the tunnel's lamps: the brightest column, for the car's paint
            continue
        fmt, w, h, levels = texture_chain(arc.data(m.diffuse))
        pos, _n, uv0, _l, tris, _s = mesh_arrays(m)
        if tris:
            img = decode_dxt_np(levels[0], w, h, fmt)
            out[m.index] = sign_column(*_sign_levels(img, _shift_uv(uv0), tris, pos, m.alpha_test))
    return out


def sign_template(t, alpha):
    """Template `t` drawn two-sided with the alpha dither of `alpha` (diff_opac_2_2sd): its five draw blocks' cull and
    colour-control registers (0x2205 0x00218000; 0x2202 0x97000017 where diff_opac_2 has 0xAA000017), the template's
    instance record. The registers are all that differ between the two effects' draw state but the shader's own [V: Suzuka's
    objects 1032 and 149]."""
    d = t.data
    for old, new in ((struct.pack(">II", 0x2205, 0x00218002), struct.pack(">II", 0x2205, 0x00218000)),
                     (struct.pack(">I", 0xAA000017), struct.pack(">I", 0x97000017))):
        if d.count(old) != 5:
            raise SystemExit(f"sign template: {d.count(old)} draw blocks with {old.hex()}, expected 5")
        d = d.replace(old, new)
    t.data = d
    t.inst_rec = alpha.inst_rec
    return t


def bake_sheet(img, anim, cw, ch, cols, rows):
    """The frame sheet of an animated sign: `rows` x `cols` cells of ch x cw texels, in play order left to right, top to
    bottom, each cell the unit square of the mesh's uv through FM1's key track (fm1anim) at the middle of its step,
    FM1's texture `img` sampled bilinear and wrapping, FM1's tint on it."""
    h, w = img.shape[:2]
    cu, cv = np.meshgrid((np.arange(cw) + 0.5) / cw, (np.arange(ch) + 0.5) / ch)
    sheet = np.zeros((rows * ch, cols * cw, 4))
    sheet[..., 3] = 255.0
    n = cols * rows
    for i in range(n):
        st = anim.state((i + 0.5) * anim.duration / n)
        u, v = fm1anim.apply_state(st, cu, cv)
        x, y = u * w - 0.5, v * h - 0.5
        x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
        fx, fy = (x - x0)[..., None], (y - y0)[..., None]
        g = lambda yy, xx: img[np.mod(yy, h), np.mod(xx, w), :3].astype(np.float64)
        cell = (g(y0, x0) * (1 - fy) * (1 - fx) + g(y0, x0 + 1) * (1 - fy) * fx
                + g(y0 + 1, x0) * fy * (1 - fx) + g(y0 + 1, x0 + 1) * fy * fx)
        r, c = i // cols, i % cols
        sheet[r * ch:(r + 1) * ch, c * cw:(c + 1) * cw, :3] = cell * np.array(st[4][:3]) / 255.0
    return sheet


def anim_sign_plans(arc, meshes, anims):
    """{FM1 mesh index: {"name", "uv": the mesh's new uv0, "ent": the texture (an FM1 entry, or ("anim", name) with
    "image": its frame sheet), "c0", "c1": the effect's constants, "kind"}} for ANIM_SIGNS."""
    out = {}
    byname = {a.mesh: a for a in anims}
    for m in meshes:
        if m.name not in ANIM_SIGNS or (m.material & 0xFF) != 23:
            continue
        an = byname[m.name]
        plan = ANIM_SIGNS[m.name]
        uv = mesh_arrays(m)[2]
        d = an.duration
        if plan[0] == "window":
            _k, cols, rows, sign = plan
            u, v = fm1anim.apply_state(an.state(0.0), uv[:, 0], uv[:, 1])
            new = np.c_[u * cols, v * rows]
            step = sign * d / (cols * rows)
            c0, c1 = (ANIM_GLOW, 0.0, step if cols > 1 else 1.0, float(cols)), (step if rows > 1 else 1.0, float(rows), 0.0, ANIM_SHINE)
            out[m.index] = {"name": m.name, "uv": new, "ent": m.diffuse, "c0": c0, "c1": c1, "kind": plan}
        else:
            _k, cw, ch, cols, rows = plan
            fmt, w, h, levels = texture_chain(arc.data(m.diffuse))
            img = decode_dxt_np(levels[0], w, h, fmt)
            # half a texel in from the cell's edge: the neighbouring frame stays out of the filtering
            hu, hv = 0.5 / cw, 0.5 / ch
            new = np.c_[hu + np.clip(uv[:, 0], 0.0, 1.0) * (1 - 2 * hu), hv + np.clip(uv[:, 1], 0.0, 1.0) * (1 - 2 * hv)]
            step = d / (cols * rows)
            out[m.index] = {"name": m.name, "uv": new, "ent": ("anim", m.name), "image": bake_sheet(img, an, cw, ch, cols, rows),
                            "c0": (ANIM_GLOW, 0.0, step, float(cols)), "c1": (step * cols, float(rows), 0.0, ANIM_SHINE),
                            "kind": plan}
    missing = set(ANIM_SIGNS) - {p["name"] for p in out.values()}
    if missing:
        raise SystemExit(f"animated signs without a mesh: {sorted(missing)}")
    return out


def take_anim_pieces(groups, plans):
    """The animated signs' pieces out of their still objects: returns {FM1 mesh index: Piece on the plan's uv}. The old
    pieces stay with no triangles, so what they shared an object with keeps its vertices, box, name and listing (the atlas
    pages keep their rectangles too: nothing else on a page moves). An object left with no triangles at all is not
    built (build_scene)."""
    out = {}
    for pieces in groups.values():
        for p in pieces:
            pl = plans.get(getattr(p, "src", -1))
            if pl is None or p.name != pl["name"]:
                continue
            if len(p.pos) != len(pl["uv"]):
                raise SystemExit(f"{p.name}: {len(p.pos)} vertices, its uv has {len(pl['uv'])}")
            q = Piece(p.name, p.pos, p.nrm, pl["uv"], None, p.tris, p.strip)
            q.src = p.src
            q.lm_ent = None
            out[p.src] = q
            p.tris = []
            p.strip = [] if p.strip is not None else None
    if len(out) != len(plans):
        raise SystemExit(f"animated signs: {len(out)} pieces found for {len(plans)} plans")
    return out


# -- FM1's signs at twice the size -------------------------------------------------------------------------------
# cfg "sharp_signs". FM1's signs are 2 to 20
# screen pixels a texel at their nearest to the line on a 1440-line screen. Real-ESRGAN's pictures (not in git)
# stand in for a sign's texture only where it is drawn: its atlas tile (build_diffuse_atlases) or its own texture
# (TextureSet.get). `arc.data` keeps the 1x texture, so everything measured from a texture stays as it was: the lit signs'
# columns, the atlas pages' members, the groups, the objects.
# Their folder for a build by hand: fm1conv\upscale\set in the FM4_SCRATCH folder (an environment variable), else none
# (FM1's textures stay); FM4ever Setup makes its own set from the player's FM1 files (ensure_art) and builds with that.
SHARP_DIR = Path(os.environ["FM4_SCRATCH"]) / "fm1conv" / "upscale" / "set" if os.environ.get("FM4_SCRATCH") else None
SHARP_TEX = r"sign|board|bill|poster|banner|logo|advert|neon|shop|store|panel|awning|marquee"
SHARP_MESH = SHARP_TEX + r"|_bb|bb\d|bb$"
# under this many screen pixels a texel at its nearest to the line (1440 lines, 60 degrees) the gain is seen only for a moment.
# 3.0 until the player looked at those between: they are in, less the three in SHARP_LEAVE
SHARP_MIN_PX = 1.5
# an atlas tile under this many takes 1.5x (2.25 x the texels, not 4 x; the streaming budget), a sign above it 2x. Textures of their
# own (repeated uv) stay powers of two, 2x: bix_template's layout and FM4's streaming have only been seen with those
SHARP_FULL_PX = 4.0
# named like signs or used by a sign's mesh, but no lettering: frames, panels, lamps, facade strips, window sheets, the skyline
# (the model flattens fine patterns)
SHARP_NOT_SIGNS = (r"s5_r0_b$|s8_l6_b$|traffic_board|startbridge_scaffold|tunnel_entpanel|s4_l17_g$|s4_r4_c$|trafficlight|tanpanel"
                   r"|graypanel|tunnel_lights|s2_r29_panel|streetlight|subwaylight|s4_r37_[abcd]$|storefront(door|win)|storefront[0-9]"
                   r"|s4_l29_a_window|s4_l24_e_storew|bk_tokyo[125]$|lightpole|traffic_sensor|s8_roadsigns$|s5_l13_met|s2_r37_lights"
                   r"|s5_sign_lowerwall|s2_r27_sign|gen_signside|s5_l12_storefront|s4_r20_a$|s4_r24_[bd]$|s7_l1_b$|s8_r1_a$"
                   r"|s5_l6_topsign|s5_l5_signhooks|s4_l18_b_storefront|s4_l20_e_storefront|altastripb|s2_r21_sign$")
# looked at one by one against the 1x texture: soft stays where the model made it worse
SHARP_LEAVE = {
    "s2_r2_02_signs": "illegible at 1x, the model draws letter-like outlines",
    "s2_r14_signs": "the small katakana goes to thin squiggles",
    "s4_r37_f": "the poster's face goes to a red blotch, its small print to blocks",
    "s2_r35_lights": "the shop lettering goes to outlines",
    "bldg_s5_r1_sign": "the illegible lettering goes to hard orange blocks",
    "s2_r2_01_signs": "small print goes to squiggles",
    "s4_l16_b": "a dot-matrix board: the dots join up into wrong strokes",
    "s9_tunnel_sign": "illegible at 1x, the model draws wavy strands",
    "s4_r1_a": "PARK CITY ISETAN and the red plates go to streaks",
    "bldg_s2_rx2_glow": "small katakana goes to bars",
    "bldg_s2_rx1_details": "the small print goes to bars",
    "s4_r26_sign": "the strokes come out much thinner",
    "bldg_s5_l9_ctopsign": "the small cartoon figures lose their faces",
    "s4_r2_a": "the couple on the poster lose their faces",
    "s4_l18_storeinterior": "a photograph of a shop: the goods melt into blobs",
    "s4_l19_f_storeinterior": "a photograph of a shop: goods and people smear",
    "traffic_sign2": "Koshukaido and the kanji garble",
    "s2_r8_signs": "the Japanese changes",
    "bldg_s5_l9_aawning": "the lettering goes to blobs",
}


# parts of a texture (x0, y0, x1, y1 in 1x texels) where the model garbles small print and the rest is well worth having: plain
# bicubic there
SHARP_SOFT = {
    # FM4's posters: "FORZA MOTORSPORT" under the logo, about 6 texels high, goes to nonsense on both models. Only
    # the upscaling tool reads this, for the approved sheet: logo_boards draws the posters from the source, and these boxes lie inside
    # Recipe 1 and 2, which the sheet's patch leaves out
    "s4_l14_c": ((27, 22, 75, 30), (160, 22, 208, 30)),
    # UNIQLO and PePe gain a lot; the shop names in the right-hand column and along the bottom go to blocks
    "s4_r37_e": ((110, 0, 128, 128), (0, 120, 128, 128)),
}
# textures on another Real-ESRGAN model than fm1upscale.MODEL
SHARP_MODELS = {}


def sharp_candidates(cfg, arc, meshes, ai_xy, leave=True):
    """{FM1 entry: {"short": name after FM1's last "__", "file": its picture's name, "wrap": its uv repeats, "lit": a lit sign draws
    it, "px": screen pixels a texel at its nearest to the line}} of the textures that show signs: by the texture's or a mesh's name or FM1's lit class 15,
    not FM1's interiors, not what an animated sign draws (FM1's class 23), DXT1 only (FM1's DXT5 ones are lamps), not
    SHARP_NOT_SIGNS. With `leave`, also not SHARP_LEAVE or under SHARP_MIN_PX. The player's pictures (cfg "texture_art", "sharp_art") always."""
    out, moving = {}, set()
    line = np.asarray(ai_xy)[::2]
    art = set(cfg.get("texture_art", {})) | set(cfg.get("sharp_art", {}))
    for m in meshes:
        if m.diffuse is not None and (m.name in ANIM_SIGNS or (m.material & 0xFF) == 23):
            moving.add(m.diffuse)
    for m in meshes:
        if m.diffuse is None or m.diffuse in moving or m.length not in (24, 28) or skip_reason(arc, m):
            continue
        name = arc.entries[m.diffuse]["name"]
        head, _s, short = name.rpartition("__")
        try:
            pos, _n, uv0, _l, tris, _st = mesh_arrays(m)
        except ValueError:
            continue
        if not len(tris):
            continue
        rec = out.get(m.diffuse)
        if rec is None:
            if ("_interiors" in head or re.search(SHARP_NOT_SIGNS, short)
                    or not (re.search(SHARP_TEX, short, re.I) or re.search(SHARP_MESH, m.name, re.I)
                            or (m.material & 0xFF) == 15)):
                continue
            rec = out[m.diffuse] = {"short": short, "file": name.replace("tex_tracks_tokyo_textures_", ""), "wrap": False,
                                    "near": 1e9, "area": 0.0, "uv": 0.0, "lit": False}
        T, p, uv = np.array(tris), np.asarray(pos), _shift_uv(uv0)
        rec["wrap"] = rec["wrap"] or bool(uv.min() < -0.02 or uv.max() > 1.02)
        rec["lit"] = rec["lit"] or (m.material & 0xFF) == 15
        rec["area"] += float(np.linalg.norm(np.cross(p[T[:, 1]] - p[T[:, 0]], p[T[:, 2]] - p[T[:, 0]]), axis=1).sum() / 2)
        du, dv = uv[T[:, 1]] - uv[T[:, 0]], uv[T[:, 2]] - uv[T[:, 0]]
        rec["uv"] += float(np.abs(du[:, 0] * dv[:, 1] - du[:, 1] * dv[:, 0]).sum() / 2)
        c = p[T].mean(1)[:, [0, 2]] * [1, -1]               # AI y = -render z
        c = c[::max(1, len(c) // 2000)]
        rec["near"] = min(rec["near"], float(np.sqrt(((c[:, None, :] - line[None, :, :]) ** 2).sum(2)).min()))
    for ent, rec in list(out.items()):
        fmt, w, h, _lv = texture_chain(arc.data(ent))
        per_m = (w * h * rec["uv"] / max(rec["area"], 1e-6)) ** 0.5
        rec["px"] = round(1247.0 / max(rec["near"], 3.0) / max(per_m, 1e-3), 2)
        if fmt != "DXT1":
            del out[ent]
        elif leave and rec["short"] not in art and (rec["short"] in SHARP_LEAVE or rec["px"] < SHARP_MIN_PX):
            del out[ent]
    return out


def sharp_textures(cfg, arc, meshes, ai_xy, rep):
    """({FM1 entry: RGBA float (2h, 2w, 4), alpha 0 / 255}, {FM1 entry: its px}) of cfg "sharp_signs", from SHARP_DIR. No folder, or a
    picture missing or made from another texture (the manifest's hash: new art): that texture stays as it is, with a log line.
    A cfg "sharp_art" picture of the same size takes the Real-ESRGAN picture's place. With cfg "sharp_signs" "base" a listed
    sign that isn't the player's art is FM1's own picture enlarged (sign_base): the manifest's entry says which, no picture."""
    if not cfg.get("sharp_signs"):
        return {}, {}
    man_path = SHARP_DIR / "manifest.json" if SHARP_DIR else None
    if man_path is None or not man_path.is_file():
        log(rep, f"sharp signs: {SHARP_DIR} not found, FM1's textures stay")
        return {}, {}
    from PIL import Image
    man = json.loads(man_path.read_text())
    man.update(_BOARD_SIGNS["man"])
    out, missing, stale, based = {}, [], [], 0
    art = set(cfg.get("texture_art", {})) | set(cfg.get("sharp_art", {}))
    picks = sharp_candidates(cfg, arc, meshes, ai_xy)
    for ent, p in picks.items():
        rec, path = man.get(p["file"]), (_BOARD_SIGNS["dir"] if p["file"] in _BOARD_SIGNS["man"] else SHARP_DIR) / f"{p['file']}.png"
        plain = cfg["sharp_signs"] == "base" and p["short"] not in art and p["file"] not in _BOARD_SIGNS["man"]
        if rec is None or (not plain and not path.is_file()):
            missing.append(p["short"])
        elif rec["source"] != _bytes_key(arc.data(ent)):
            stale.append(p["short"])
        elif plain:
            out[ent] = sign_base(arc, ent).astype(np.float64)
            based += 1
        else:
            rel = cfg.get("sharp_art", {}).get(p["short"])
            if rel:
                # the dev tree's PNG; FM4ever Setup's set holds the player's edit under the sign's own name (ensure_art)
                path = art_dir(cfg) / rel if (art_dir(cfg) / rel).is_file() else path
            out[ent] = np.asarray(Image.open(path).convert("RGBA"), np.float64)
            if rel and out[ent].shape[:2] != (rec["h"], rec["w"]):
                raise SystemExit(f"{path}: {out[ent].shape[1]}x{out[ent].shape[0]}, {p['short']} is {rec['w']}x{rec['h']}")
    log(rep, f"sharp signs: {len(out)} textures at twice the size from {SHARP_DIR}"
             + (f" ({based} of them FM1's own picture enlarged, no upscaler)" if based else "")
             + (f"; no picture, 1x stays: {sorted(missing)}" if missing else "")
             + (f"; made from another texture, 1x stays (run the upscaler): {sorted(stale)}" if stale else ""))
    return out, {e: p["px"] for e, p in picks.items()}


def sharp_tile(rgba, keep_alpha, full):
    """A sharp picture as an atlas tile (uint8): 2x if `full`, else 1.5x (multiples of 4), 1.5x too where 2x and its pad would be
    over a page."""
    from PIL import Image
    im = sharp_image(rgba, keep_alpha)
    h, w = im.shape[:2]
    if not full or max(w, h) + 4 * DIFFUSE_PAD > DIFFUSE_ATLAS_PAGE:
        w2, h2 = (w * 3 // 4 + 2) // 4 * 4, (h * 3 // 4 + 2) // 4 * 4
        a = np.asarray(Image.fromarray(np.uint8(np.round(im[..., 3]))).resize((w2, h2), Image.LANCZOS), np.float64)
        rgb = [np.asarray(Image.fromarray(np.uint8(np.round(im[..., k]))).resize((w2, h2), Image.LANCZOS)) for k in range(3)]
        im = np.dstack(rgb + [np.where(a >= 128, 255, 0)])
    return np.uint8(np.round(im))


def sharp_image(rgba, keep_alpha):
    """A sharp picture as drawn: an opaque object shows FM1's black under the holes, as the 1x DXT1 blocks read."""
    if keep_alpha:
        return rgba
    out = rgba.copy()
    out[out[..., 3] < 128, :3] = 0.0
    out[..., 3] = 255.0
    return out


# -- the art FM4ever Setup ships, and what it makes on the player's PC --------------------------------------------
# -3. Nothing of FM1's ships: <art>\patches (data\art\fm1tracks\<env>\patches in the dev tree, staged by
# stage_converter.py; `stage-art` makes it) holds FM4ever's picture as it is, the logo as its changed pixels over
# the logo keyed from the player's FM1 disc, the brake boards as FM4ever's own drawing (left) and a residual over
# the player's texture (right), and the sign pictures as residuals (scripts\art\sign_patch.py). ensure_art puts
# them back, on the player's PC, from the five files of their disc. The sky's clouds, the track-select clock and
# the maps are made by the build from the player's FM4 and FM1 data anyway.
#
# The four boards with FM4 / Xbox 360 logos: made on the player's PC from their own FM4 files, with only the player's margins,
# seams and paint in patches (logo_board.py, logo_boards). Nothing of the logos, the sources or the PSDs ships.
LOGO_BOARDS = ("race_forza_sign", "bldg_s5_l10_billboard", "s4_l14_c", "s5_sign_bb")
# the sheets drawn from scratch on their left: 512 x 512 (FM1's are 128 x 128), the four boards in the left 256 columns
# (FM4ever's drawing; its digits are Arial Bold glyphs: THIRD-PARTY-NOTICES.txt), FM1's board back and post on the right
BRAKE_KEEP = 256
BRAKE_FACTOR = 4
# what a build reads of the disc [M: a read trace]; `manifest` hashes them
FM1_FILES = {"tokyo": ("media/cabs/Mega.ca2", "media/Tracks/Tokyo/QuickPreview1.xb2", "media/Tracks/Tokyo/QuickPreview1.pvs",
                       "media/Tracks/Tokyo/QuickPreview1.col", "media/FrontEnd/Loading_Track_bkgd/Load_Tokyo.xpr")}
# Only logged (zip_check): another numpy or Pillow build may round differently, and nobody has
# tried one. The zips are LZX (fzip.TRACK_ZIP_METHOD): the same entries as the stored zips of
# KNOWN_ZIPS_STORED, which FM4_ZIP_LZX=0 builds (checked: the LZX zips rewritten stored give those
# hashes). 4107_pri_65.zip: its database's ContentOffersMapping id 5520 -> 4107000
# (fm3track.mapping_id), nothing else (was a40c05b7... / c40b6cdd..., stored d626847f... /
# 84808a98...). Tokyo_pri_65.zip: the sky's clouds_wrap, only the sky texture's two entries
# (_0x00000c66.bix / _b.bix; _0x00000c65 with no logo boards) changed (was bbdaa008... /
# 520970cb..., stored d2a4be7e... / 1eb49d7f...); 4107_pri_65.zip unchanged. Both (cfg
# "sharp_signs" "base": 147 signs FM1's own picture enlarged, not Real-ESRGAN's): only those signs'
# textures and 18 texture slots' stand-in colours (the .pvs) changed (every board was d3e2cae6... /
# 5f905915..., stored 371a98ce... / c51e0b30...; no logo boards 93729aac... / baff586b..., stored
# 94d60dfb... / 5259439c...). Tokyo_pri_65.zip again the same day (cfg "cutout_alpha": 49 small
# cut-out textures keep their see-through texels): only those textures changed (every board was
# db2e8317..., stored e7e9e936...; no logo boards 3a00e37c..., stored f9cdb424...); 4107_pri_65.zip
# unchanged. 4107_pri_65.zip since the follow-up: its 8 menu pictures moved to 4107UI_pri_70.zip
# (fm3track.write_offer_zips), the other entries' bytes the same (every board was eb1d9faa... /
# stored c470161c...; no logo boards 3ccce73d... / 3f1d26f7...). Both values from this PC's
# --art-patches builds of that day, whose Tokyo_pri_65.zip already differed from its known value
# before the change (a69188ec... / c934ecac..., stored a4eac6d4... / f971acec...): these four had
# not been updated. Tokyo_pri_65.zip (cfg "mirror_pass"): the four values below are builds with
# that change; the other two zips are unchanged.
KNOWN_ZIPS = {
    "every board": {"Tokyo_pri_65.zip": "3167c7a2b4437ca85afda283c57151643fa2adf73145e78bd7a1fcb18b9305f0",
                    "4107_pri_65.zip": "ccac907f6fd997b71bae1099159d81996a51fbf500dfba0ea7187c110bbfda9e",
                    "4107UI_pri_70.zip": "414b965bd5bf3d216034dba092736faa807b62c7c5fc13b4dcb4b77f6233e60f"},
    "no logo boards": {"Tokyo_pri_65.zip": "8171c75e6b4e0c1dfbf4187f96e188df2f7a43cafeacd51ef7fc3497b0e1abc2",
                       "4107_pri_65.zip": "4ccc4a985894082b204dd8ac751e6b60afaa4f63d298cf29800af9f18c08f5dd",
                       "4107UI_pri_70.zip": "414b965bd5bf3d216034dba092736faa807b62c7c5fc13b4dcb4b77f6233e60f"},
}
KNOWN_ZIPS_STORED = {
    "every board": {"Tokyo_pri_65.zip": "bb8536084da55cd0f2501f1c26468abfafde778509f2f26bcacdefe27b750155",
                    "4107_pri_65.zip": "11f1f27dd45b7477bb6dc5f7f7bf73d94438424cfd537066a22d73772a324167",
                    "4107UI_pri_70.zip": "ae83a99a274cb1ef32a6a4dbb75284fdc537852ef1c169e0ee6a7788f50e8db4"},
    "no logo boards": {"Tokyo_pri_65.zip": "2ee2b5f93d116efc55ec6f1e6772befd68e617e9adee3f393f9e2a2601457bb5",
                       "4107_pri_65.zip": "edbeb82a9d9f9ce3f09d7670ee3322c95fa1081aeac31375099764b3c7bef6b2",
                       "4107UI_pri_70.zip": "ae83a99a274cb1ef32a6a4dbb75284fdc537852ef1c169e0ee6a7788f50e8db4"},
}
_PROGRESS = None             # build --progress / --stop-file: {"on": bool, "stop": path or None}
# the dev tree's 2x pictures of the logo boards, over SHARP_DIR's set (build; setup's are in the set it makes)
_BOARD_SIGNS = {"dir": None, "man": {}}


def _progress(frac, what=""):
    """`frac` of a build done, as a line setup reads (@progress, step "track"); the stop file checked here (exit 2)."""
    if _PROGRESS is None:
        return
    if _PROGRESS["on"]:
        print("@progress " + json.dumps({"step": "track", "what": what, "done": int(frac * 1000), "total": 1000}), flush=True)
    if _PROGRESS["stop"] and Path(_PROGRESS["stop"]).exists():
        print("stopped (stop file)", flush=True)
        raise SystemExit(2)


def art_dir(cfg):
    """data\\art\\fm1tracks\\<track>; under FM4_DATA (FM4ever Setup's staging) the staging's copy of what ships."""
    return fm3track.DATA / "art" / "fm1tracks" / cfg["fm1"].lower()


def _art_modules():
    sys.path.insert(0, str(ROOT / "scripts" / "art"))
    import sign_patch
    import track_art_patch
    return sign_patch, track_art_patch


def _logo_board():
    sys.path.insert(0, str(ROOT / "scripts" / "art"))
    import logo_board
    return logo_board


def sign_base(arc, ent, factor=2):
    """FM1's texture `ent` (an archive texture_art has not touched) at `factor` times its size, RGBA uint8: the baseline of a
    patch. Holes filled as the upscaling tool fills them for the model."""
    sp, _tap = _art_modules()
    fmt, w, h, lv = texture_chain(arc.data(ent))
    img = decode_dxt_np(lv[0], w, h, fmt).astype(np.float64)
    holes = img[..., 3] < 128
    rgb = fill_unused(img, ~holes)[..., :3] if holes.any() and not holes.all() else img[..., :3]
    return sp.resample(np.uint8(np.round(rgb)), img[..., 3], factor)


def _art_chain(hf, img):
    """A picture (float RGBA) as the DXT1 chain texture_art makes of it."""
    h, w = img.shape[:2]
    return b"".join(hf.encode_level(18, lv) for lv in hf.mip_chain(img, max(w, h).bit_length()))


def _board_entry(arc, short):
    return next(e for e in arc.entries if e["name"].endswith("__" + short))


def _board_fm1(arc, short):
    """FM1's board, RGB uint8 (the board's blocks hold no holes)."""
    fmt, w, h, lv = texture_chain(arc.data(_board_entry(arc, short)["i"]))
    return np.array(decode_dxt_np(lv[0], w, h, fmt)[..., :3])


def _board_sources(lb, wanted, rep):
    """{source: RGB array} of the FM4 files, each checked by the hash of its decoded pixels ({source: sha1} `wanted`); a source that
    isn't there or doesn't match is left out, with a log line."""
    import fzip
    import stfs
    out = {}
    game = fm3track.DATA / "extracted" / "disc1"
    for sid, sha in wanted.items():
        try:
            a = lb.read_source(game, sid, ci, _hf(), fzip, stfs)
        except Exception as e:      # a file missing or unreadable: an FM4 edition this recipe doesn't know
            log(rep, f"logo boards: {sid} can't be read from {game} ({type(e).__name__}: {e})")
            continue
        if lb.pixels_sha1(a) != sha:
            log(rep, f"logo boards: {sid} isn't the picture these boards were made from (another edition of FM4?)")
            continue
        out[sid] = a
    return out


def logo_boards(cfg, src, arc, sign_dir, man, rep):
    """The four boards that hold FM4 / Xbox 360 logos (LOGO_BOARDS), rebuilt on this PC from the FM4 files in the data folder, FM1's
    board (`arc`, untouched) and the player's margins, seams and paint from <art>\\patches (scripts\\art\\logo_board.py).
    Each board's PNG goes to art_dir(cfg) / cfg["texture_art"][short], which texture_art takes, and its 2x picture to
    sign_dir / f"{file}.png" with man[file] = {"source": _bytes_key(the board's chain as texture_art makes it), "w": ..,
    "h": ..}. A board with a source that isn't there or doesn't match, or a patch that doesn't fit, keeps FM1's own, at
    1x, with a log line: the build goes on. KNOWN_ZIPS["every board"] says whether the result is the approved build's."""
    from PIL import Image
    sp, _tap = _art_modules()
    adir, pdir = art_dir(cfg), art_dir(cfg) / "patches"
    boards = [b for b in LOGO_BOARDS if b in cfg.get("texture_art", {})]
    for short in boards:
        (adir / cfg["texture_art"][short]).unlink(missing_ok=True)
    index = json.loads((pdir / sp.INDEX).read_text(encoding="utf-8")) if (pdir / sp.INDEX).is_file() else {}
    if not index.get("boards"):
        log(rep, f"logo boards: no patches in {pdir} (fm1env.py stage-art): FM1's boards stay")
        return 0
    lb = _logo_board()
    sources = _board_sources(lb, index["board_sources"], rep)
    hf = _hf()
    made, off = 0, []
    for n, short in enumerate(boards):
        _progress(0.047 + 0.003 * n / len(boards), "signs")
        m = index["boards"][short]
        try:
            need = {l["source"] for l in m["layers"]}
            if need - set(sources):
                log(rep, f"logo boards: {short} keeps FM1's board: no {sorted(need - set(sources))}")
                continue
            layers = [dict(l, patch=sp.load(pdir / l["file"])) for l in m["layers"]]
            plate = sp.load(pdir / m["plate"]) if m.get("plate") else None
            ent = _board_entry(arc, short)["i"]
            sheet = sp.apply(sign_base(arc, ent), sp.load(pdir / m["sheet"]))
            one, two = lb.composite(_board_fm1(arc, short), layers, sources, plate, sheet[..., :3])
        except (OSError, ValueError, KeyError) as e:
            log(rep, f"logo boards: {short} keeps FM1's board: its patch doesn't fit ({e})")
            continue
        if sp.sha1(one) != m["sha1"] or sp.sha1(two) != m["sha1_2x"]:
            off.append(short)
        path = adir / cfg["texture_art"][short]
        path.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(one, "RGB").save(path)
        img = np.dstack([one.astype(np.float64), np.full(one.shape[:2], 255.0)])
        Path(sign_dir).mkdir(parents=True, exist_ok=True)
        Image.fromarray(np.dstack([two, np.full(two.shape[:2], 255, np.uint8)]), "RGBA").save(Path(sign_dir) / f"{m['file']}.png")
        man[m["file"]] = {"source": _bytes_key(_art_chain(hf, img)), "w": two.shape[1], "h": two.shape[0]}
        made += 1
    log(rep, f"logo boards: {made} of {len(boards)} from the player's FM4 files"
             + (f"; not the developer's pictures (another numpy or Pillow build?), used all the same: {off}" if off else ""))
    return made


def ensure_art(cfg, src, sign_dir, rep):
    """What <art>\\patches makes on the player's PC, from their own FM1 files; returns the sign pictures' folder (SHARP_DIR's form).
    Each picture is checked against the developer's by its hash, and only logged if it differs: a different numpy or Pillow
    build could round a resample differently, and the patched picture is then still as good as the eye can tell. Nothing is
    made where the PNG is there (the dev tree)."""
    from PIL import Image
    sp, tap = _art_modules()
    adir, pdir = art_dir(cfg), art_dir(cfg) / "patches"
    index = json.loads((pdir / sp.INDEX).read_text(encoding="utf-8"))
    arc = f1.Archive("QuickPreview1.xb2", src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2"))
    by_file = {e["name"].replace("tex_tracks_tokyo_textures_", ""): e["i"] for e in arc.entries}
    meta = index.get("logo")
    if meta and not (adir / meta["dst"]).is_file():
        try:
            base = np.asarray(picture_logo(src.read(loading_xpr(cfg)), cfg["logo_box"]))
            img = tap.read(pdir, meta["name"], base, meta)
            (adir / meta["dst"]).parent.mkdir(parents=True, exist_ok=True)
            img.save(adir / meta["dst"])
            log(rep, f"art: the logo, the player's patch over FM1's keyed logo ({meta['pixels']} pixels)")
        except ValueError as e:
            log(rep, f"art: the logo's patch doesn't fit ({e}): FM1's keyed logo stays")
    for short, m in index.get("sheets", {}).items():
        if (adir / m["dst"]).is_file():
            continue
        base = sign_base(arc, next(e["i"] for e in arc.entries if e["name"].endswith("__" + short)), m["factor"])[..., :3]
        out = sp.apply(base, sp.load(pdir / m["file"]), m["keep"])
        if sp.sha1(out) != m["sha1"]:
            log(rep, f"art: {short}: not the developer's picture (another numpy or Pillow build?), used all the same")
        (adir / m["dst"]).parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(out, "RGB").save(adir / m["dst"])
    log(rep, f"art: {len(index.get('sheets', {}))} brake board sheets")
    sign_dir = Path(sign_dir)
    sign_dir.mkdir(parents=True, exist_ok=True)
    man, off = {}, []
    signs = index.get("signs", {}) if cfg.get("sharp_signs") else {}
    based = 0
    for n, (file, m) in enumerate(signs.items()):
        if n % 16 == 0:
            _progress(0.002 + 0.045 * n / len(signs), "signs")
        man[file] = {"source": m["source"], "w": m["w"], "h": m["h"]}
        if m.get("base"):
            # FM1's own picture enlarged (cfg "sharp_signs" "base"): sharp_textures makes it, only the entry is needed
            based += 1
            continue
        out = sp.apply(sign_base(arc, by_file[file]), sp.load(pdir / m["file"]))
        if sp.sha1(out) != m["sha1"]:
            off.append(file)
        Image.fromarray(out, "RGBA").save(sign_dir / f"{file}.png")
    logo_boards(cfg, src, arc, sign_dir, man, rep)
    (sign_dir / "manifest.json").write_text(json.dumps(man, indent=0, sort_keys=True), encoding="utf-8")
    log(rep, f"art: {len(man) - based} sign pictures from their patches over the player's FM1 textures, {based} FM1's own enlarged"
             + (f"; not the developer's pictures (another numpy or Pillow build?), used all the same: {off}" if off else ""))
    return sign_dir


def stage_boards(cfg, arc, sharp, pdir, index, keep):
    """(dev tree) The patches of the four logo boards, from the player's PSDs (<art>\\rebuilt-boards), FM4's files and the approved sign
    pictures (`sharp`, made from the earlier edits): index["boards"] and index["board_sources"], the patch files, their names in
    `keep`. Each board's result is what logo_boards makes on a player's PC."""
    import fzip
    import stfs
    import psd_layers
    from PIL import Image
    sp, _tap = _art_modules()
    lb = _logo_board()
    adir = art_dir(cfg)
    game = fm3track.DATA / "extracted" / "disc1"
    sources = {sid: lb.read_source(game, sid, ci, _hf(), fzip, stfs) for sid in lb.SOURCES}
    index["board_sources"] = {sid: lb.pixels_sha1(a) for sid, a in sources.items()}
    index["boards"] = {}
    for short in LOGO_BOARDS:
        psd_path = adir / "rebuilt-boards" / f"{short}.psd"
        psd = psd_layers.read(psd_path)
        ent = _board_entry(arc, short)
        file = ent["name"].replace("tex_tracks_tokyo_textures_", "")
        fm1 = _board_fm1(arc, short)
        layers, plate, keepout, notes = lb.make_patches(psd, short, fm1, sources)
        edit = adir / "originals" / "boards" / f"{short}_edit.png"
        base = sign_base(arc, ent["i"])
        approved = np.asarray(Image.open(sharp / f"{file}.png").convert("RGB"))
        mask = lb.enlarge(np.uint8(lb.sheet_mask(short, layers, plate, np.asarray(Image.open(edit).convert("RGB")), fm1)) * 255)
        target = np.dstack([lb.blend(approved, base[..., :3], mask), base[..., 3]])
        sheet = sp.make(target, base)
        rec = {"file": file, "psd": hashlib.sha256(psd_path.read_bytes()).hexdigest()[:16], "sheet": f"board__{short}__sheet.png", "layers": []}
        sp.save(sheet, pdir / rec["sheet"])
        keep.add(rec["sheet"])
        if plate is not None:
            rec["plate"] = f"board__{short}__plate.png"
            sp.save(plate, pdir / rec["plate"])
            keep.add(rec["plate"])
        for l in layers:
            name = f"board__{short}__{l['name'].lower().replace(' ', '_')}.png"
            sp.save(l["patch"], pdir / name)
            keep.add(name)
            rec["layers"].append({"file": name, "source": l["source"], "draw": l["draw"], "poster": l["poster"], "box": l["box"],
                                  "left": l["left"], "top": l["top"]})
        one, two = lb.composite(fm1, layers, sources, plate, target[..., :3])
        rec["sha1"], rec["sha1_2x"] = sp.sha1(one), sp.sha1(two)
        index["boards"][short] = rec
        d = np.abs(one.astype(np.int16) - psd["merged"]).max(axis=2)
        print(f"{short}: " + "; ".join(notes))
        print(f"{short}, against the flattened PSD: art pixels off by over 24: {int(((d > 24) & keepout).sum())} of {int(keepout.sum())}; "
              f"elsewhere over 6: {int(((d > 6) & ~keepout).sum())}, over 2: {int(((d > 2) & ~keepout).sum())}")


def stage_art(args):
    """(dev tree) <art>\\patches from the dev tree's art and sign pictures and FM1's disc: everything ensure_art needs, each patch
    applied once here and checked; only changed files are written, stale ones removed. Takes minutes: stage_converter.py copies
    the result, so run this after a change of the art, a sign picture or a logo board's PSD. Of LOGO_BOARDS only what stage_boards
    makes: no logo, no source, no PSD."""
    from PIL import Image
    sp, tap = _art_modules()
    cfg = ENVS[args.env]
    adir, pdir = art_dir(cfg), art_dir(cfg) / "patches"
    sharp = Path(args.sharp_dir) if args.sharp_dir else SHARP_DIR
    if sharp is None:
        raise SystemExit("no sign pictures' folder: pass --sharp-dir <folder> (or set FM4_SCRATCH)")
    src = Fm1Source(args.source or FM1_ISO)
    xb2 = src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2")
    arc_fm1, arc_art = f1.Archive("QuickPreview1.xb2", xb2), f1.Archive("QuickPreview1.xb2", xb2)
    texture_art(cfg, arc_art, [])
    index, keep = {"signs": {}, "sheets": {}}, set()
    # the logo: the player's changed pixels over the logo keyed from the disc (track_art_patch's form)
    rel = cfg["logo_png"]
    stem = Path(rel).stem
    base = np.asarray(picture_logo(src.read(loading_xpr(cfg)), cfg["logo_box"]))
    index["logo"] = tap.write(pdir, stem, base, Image.open(adir / rel), {"name": stem, "dst": rel, "base": "logo"})
    keep |= {f"{stem}.values.png", f"{stem}.select.png"}
    # the brake board sheets
    for short, rel in cfg["texture_art"].items():
        if short in LOGO_BOARDS:
            continue
        pic = np.asarray(Image.open(adir / rel).convert("RGB"))
        base = sign_base(arc_fm1, next(e["i"] for e in arc_fm1.entries if e["name"].endswith("__" + short)), BRAKE_FACTOR)[..., :3]
        res = sp.make(pic, base, BRAKE_KEEP)
        if (sp.apply(base, res, BRAKE_KEEP) != pic).any():
            raise SystemExit(f"{short}: the patch does not give the picture back")
        name = f"sheet__{short}.png"
        sp.save(res, pdir / name)
        keep.add(name)
        index["sheets"][short] = {"file": name, "dst": rel, "keep": BRAKE_KEEP, "factor": BRAKE_FACTOR, "sha1": sp.sha1(pic)}
    # the sign pictures the build uses, as the build picks them (the dev tree's art in place)
    man = json.loads((sharp / "manifest.json").read_text())
    stage_boards(cfg, arc_fm1, sharp, pdir, index, keep)
    geo = f1.read_mlp(src.mega_file(f"ai\\drivatarv2\\{cfg['fm1_ai']}geometry.bin"))
    picks = sharp_candidates(cfg, arc_art, f1.read_model(arc_art), np.c_[geo["fWaypointX"], geo["fWaypointY"]])
    left = []
    for ent, p in picks.items():
        rec = man.get(p["file"])
        if p["short"] in LOGO_BOARDS or rec is None or rec["source"] != _bytes_key(arc_art.data(ent)):
            left.append(p["short"])
            continue
        art = cfg.get("sharp_art", {}).get(p["short"])
        if cfg.get("sharp_signs") == "base" and not art:
            # FM1's own picture enlarged on the player's PC (sharp_textures): the entry only, no patch, nothing of the upscaler
            index["signs"][p["file"]] = {"base": True, "source": rec["source"], "w": rec["w"], "h": rec["h"]}
            continue
        pic = np.asarray(Image.open(adir / art if art else sharp / f"{p['file']}.png").convert("RGBA"))
        base = sign_base(arc_fm1, ent)
        res = sp.make(pic, base)
        if (sp.apply(base, res) != pic).any():
            raise SystemExit(f"{p['short']}: the patch does not give the picture back")
        name = f"{p['file']}.png"
        sp.save(res, pdir / name)
        keep.add(name)
        index["signs"][p["file"]] = {"file": name, "source": rec["source"], "w": rec["w"], "h": rec["h"], "sha1": sp.sha1(pic)}
    index["signs"] = dict(sorted(index["signs"].items()))
    text = json.dumps(index, indent=1, sort_keys=True) + "\n"
    if not (pdir / sp.INDEX).is_file() or (pdir / sp.INDEX).read_text(encoding="utf-8") != text:
        (pdir / sp.INDEX).write_text(text, encoding="utf-8", newline="\n")
    keep.add(sp.INDEX)
    for p in sorted(pdir.glob("*")):
        if p.is_file() and p.name not in keep:
            p.unlink()
    size = sum(p.stat().st_size for p in pdir.glob("*"))
    print(f"{args.env}: {len(index['signs'])} sign pictures, {len(index['sheets'])} sheets and the logo -> {pdir}: {len(keep)} files, "
          f"{size / 2 ** 20:.1f} MiB; left out (no picture, another texture, or a logo board): {sorted(left)}")
    return 0


def write_manifest_entries(args):
    """(dev tree) this environment's disc files (sizes and SHA-1s, from `--source`) and art in convert_manifest.json: the entries
    `convert_sources.py prepare --tracks` stages and setup's bundle holds. track-manifest keeps them (they aren't traced)."""
    import hashlib as hl
    sys.path.insert(0, str(ROOT / "scripts" / "data"))
    import convert_sources
    cfg = ENVS[args.env]
    src = Fm1Source(args.source or FM1_ISO)
    files = []
    for rel in FM1_FILES[args.env]:
        data = src.read(rel)
        files.append([rel, len(data), hl.sha1(data).hexdigest()])
    doc = json.loads(convert_sources.MANIFEST.read_text(encoding="utf-8"))
    doc["track_trees"] = [t for t in doc["track_trees"] if t["track"] != args.env] + [
        {"tree": "fm1/disc1", "kind": "image", "sources": ["fm1.disc"], "track": args.env, "files": files}]
    doc["track_art"][args.env] = {"dir": f"art/fm1tracks/{cfg['fm1'].lower()}", "files": [cfg["picture_png"]], "patched": [],
                                  "made": [], "patch_folder": True}
    convert_sources.write_manifest(convert_sources.MANIFEST, doc)
    print(f"{args.env}: {len(files)} disc files, {sum(f[1] for f in files):,} bytes -> {convert_sources.MANIFEST}")
    return 0


def zip_check(cfg, pkg, rep):
    """The two zips' SHA-256 against the known value (KNOWN_ZIPS), in the log only: never a failure."""
    boards = sum((art_dir(cfg) / rel).is_file() for short, rel in cfg.get("texture_art", {}).items() if short in LOGO_BOARDS)
    which = "every board" if boards == len(LOGO_BOARDS) else "no logo boards" if not boards else None
    dz = pkg / "Media" / "DLCZips"
    for name in (f"{cfg['env']}_pri_65.zip", f"{cfg['offer']}_pri_65.zip", fm3track.ui_zip_name(cfg["offer"])):
        if not (dz / name).is_file():
            continue
        h = hashlib.sha256()
        with open(dz / name, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        known = KNOWN_ZIPS if TRACK_ZIP_METHOD else KNOWN_ZIPS_STORED
        want = known.get(which, {}).get(name) if cfg.get("sharp_signs") else None
        note = "" if not want else f": the known value ({which})" if want == h.hexdigest() else \
            f": differs from the known value {want} ({which}; another numpy or Pillow build?)"
        log(rep, f"zip check: {name} SHA-256 {h.hexdigest()}{note}")



# -- the render archive and the visibility ---------------------------------------------------------------------
def texture_art(cfg, arc, rep):
    """The player's opaque pictures (cfg "texture_art") in place of FM1 textures: `arc.data` returns them as DXT1 chains, the
    form FM1 keeps its own in, so atlases, covers and streaming treat them like any other texture. Same aspect as the
    original, power-of-two sides. A file not on this PC leaves FM1's texture."""
    from PIL import Image
    hf = _hf()
    new = {}
    for short, rel in cfg.get("texture_art", {}).items():
        path = art_dir(cfg) / rel
        ent = next(e for e in arc.entries if e["name"].endswith("__" + short))
        if not path.is_file():
            log(rep, f"texture art: {path} not found, FM1's {short} stays")
            continue
        img = np.asarray(Image.open(path).convert("RGBA"), np.float64)
        _f, w0, h0, _l = texture_chain(arc.data(ent["i"]))
        h, w = img.shape[:2]
        if w * h0 != h * w0 or w & (w - 1) or h & (h - 1):
            raise ValueError(f"{path}: {w} x {h}, want a power-of-two size with the aspect of {w0} x {h0}")
        img[..., 3] = 255
        new[ent["i"]] = _art_chain(hf, img)
        log(rep, f"texture art: {short} from {rel} ({w} x {h})")
    if cfg.get("tunnel_light"):
        # the tunnel's shell darker (TUNNEL_DIM, a gamma-space factor as FM4 reads these textures)
        for ent in arc.entries:
            if re.search(TUNNEL_TEX, ent["name"]) and ent["i"] not in new:
                fmt, w, h, lv = texture_chain(arc.data(ent["i"]))
                if fmt == "DXT1":
                    img = decode_dxt_np(lv[0], w, h, fmt).astype(np.float64)
                    img[..., :3] *= TUNNEL_DIM ** (1 / 2.2)
                    new[ent["i"]] = b"".join(hf.encode_level(18, x) for x in hf.mip_chain(img, max(w, h).bit_length()))
            elif re.search(TUNNEL_LAMP_TEX, ent["name"]):
                # the lamps' colour neutral at their brightest: FM1's is warm (224, 187, 161), which clips to white in the scene but
                # read yellow in the dimmer reflection
                fmt, w, h, lv = texture_chain(arc.data(ent["i"]))
                img = decode_dxt_np(lv[0], w, h, fmt).astype(np.float64)
                lum = img[..., :3].mean(2)
                top = img[..., :3][lum >= np.percentile(lum, 95)].mean(0)
                img[..., :3] = np.clip(img[..., :3] * top[1] / top, 0.0, 255.0)
                new[ent["i"]] = b"".join(hf.encode_level(20 if fmt == "DXT5" else 18, x) for x in hf.mip_chain(img, len(lv)))
    if new:
        plain = arc.data

        def data(entry):
            k = entry if isinstance(entry, int) else arc.by_name[entry]["i"] if isinstance(entry, str) else entry["i"]
            return new[k] if k in new else plain(entry)
        arc.data = data


def keep_listing(o, names, peers):
    """Object `o` listed as what its pieces shared an object with at 1x (build_diffuse_atlases' `peers`)."""
    was = [peers[getattr(n, "src", -1)] for n in names if getattr(n, "src", -1) in peers]
    if was:
        o["list_srcs"] = sorted(set().union(*(w[0] for w in was)) | set(o["srcs"]))
        o["list_min"] = np.minimum.reduce([o["min"]] + [w[1] for w in was])
        o["list_max"] = np.maximum.reduce([o["max"]] + [w[2] for w in was])


def build_scene(cfg, src, donor, stage, rep, proof=None):
    """(render-archive entries {name: bytes}, objects [dict], the .pvs, texture sizes) of FM1's track."""
    global _SRC_KEY
    xb2 = src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2")
    _SRC_KEY = hashlib.sha1(xb2).hexdigest()[:20]
    arc = f1.Archive("QuickPreview1.xb2", xb2)
    global _UV_SCALE
    _UV_SCALE = tuple(v / 65536.0 for v in f1.uv_scale(arc)) if cfg.get("fm1_uv_scale") else None
    texture_art(cfg, arc, rep)
    _progress(0.055, "the scene")
    meshes = f1.read_model(arc)
    geo = f1.read_mlp(src.mega_file(f"ai\\drivatarv2\\{cfg['fm1_ai']}geometry.bin"))
    ai_xy = np.c_[geo["fWaypointX"], geo["fWaypointY"]]
    _ANIM_DUP.clear()
    _ANIM_DUP.update(anim_duplicates(meshes))
    _FAR_STANDS.clear()
    global _TUNNEL_LAMPS, _TUNNEL_CENTRE, _ROAD_SHADOWS, _ROAD_COVER, _CUBE_MIN, _CUBE_DROP, _STREET_LAMPS, _SKIP_MESHES, _ROAD_MESH, _ROAD_FAR_OWN
    _TUNNEL_LAMPS, _TUNNEL_CENTRE, _ROAD_COVER = None, None, None
    _SKIP_MESHES = cfg.get("skip_meshes")
    _ROAD_MESH = cfg.get("road_shadow_mesh", ROAD_SHADOW_MESH)
    _ROAD_FAR_OWN = bool(cfg.get("road_far_own_vertices"))
    _CUBE_MIN = cfg.get("cube_min", 0.0)
    _CUBE_DROP = CUBE_SLOTS if cfg.get("mirror_pass") else CUBE_SLOTS + MIRROR_SLOTS
    _STREET_LAMPS = cfg.get("street_lamps", 0.0) if proof is None else 0.0
    _ROAD_SHADOWS = bool(cfg.get("road_shadows")) and proof is None
    global _ROAD_LIFT, _ROAD_LINES, _ROAD_FADE, _ROAD_BAKE
    _ROAD_LIFT, _ROAD_FADE, _ROAD_BAKE = None, None, None
    _ROAD_LINES = bool(cfg.get("road_lines_receive")) and _ROAD_SHADOWS
    if _ROAD_SHADOWS and cfg.get("road_sun_lift"):
        so = cfg["settings_override"]
        _ROAD_LIFT = dict(cfg["road_sun_lift"], dark=np.array([float(so["DarkColor"][c]) for c in "rgb"]),
                          light=np.array([float(so["LightColor"][c]) for c in "rgb"]))
        if cfg.get("road_shade_fade"):
            # (the band's lightmap runs from ShadowColor: road_fade_image)
            _ROAD_FADE = float(cfg["road_shade_fade"])
            _ROAD_LIFT["shadow"] = np.array([float(so["ShadowColor"][c]) for c in "rgb"])
        if cfg.get("road_bake"):
            _ROAD_BAKE = dict(ROAD_BAKE_DEFAULTS, **cfg["road_bake"])
            _ROAD_LIFT["shadow"] = np.array([float(so["ShadowColor"][c]) for c in "rgb"])
    overhead = []
    if cfg.get("tunnel_light") and proof is None and _AI_PTS is not None:
        roof = roof_triangles(arc, meshes)
        roofed = roofed_waypoints(cfg, src, _AI_PTS)
        lamps_, _who, lamp_mesh, bright, dark = tunnel_wall_lamps(arc, meshes)
        row = tunnel_centre_lamps(_AI_PTS, roofed, roof, lamps_)
        _TUNNEL_LAMPS = np.vstack([lamps_] + [np.array([c for c, _a in row])] if row else [lamps_])
        _TUNNEL_CENTRE = {"row": row, "mesh": lamp_mesh, "bright": bright, "dark": dark}
        overhead = overhead_pieces(_AI_PTS, roofed)
    _progress(0.1, "the scene")
    tri_scene = scene_triangles(arc, meshes) if proof is None else None
    global _BAKE
    _BAKE = {"geom": [], "scene": tri_scene} if any(
        lk.get("lightmaps", {}).get("fm1", {}).get("kind") == "bake" for lk in looks(cfg)) else None
    _progress(0.15, "the scene")
    if _ROAD_SHADOWS and tri_scene is not None and _AI_PTS is not None:
        occ = road_occluders(tri_scene, {m.index: m.name for m in meshes}, cfg.get("road_sun_ignore", ()))
        # towards the sun in the objects' frame: z = -render z
        sx, sy, sz = sun_vector(cfg)
        sun = np.array([sx, sy, -sz])
        # (cached on its inputs: the line, the occluders, the sun)
        pts_, shade_ = _memo("roadsun", [road_sun_points], lambda: road_sun_points(_AI_PTS, occ, sun),
                             data_key=_bytes_key(np.asarray(_AI_PTS, float), [occ[k] for k in sorted(occ)], tuple(sun)))
        _ROAD_COVER = {"occ": occ, "sun": sun, "pts": pts_, "shade": shade_}
        log(rep, f"road shadows: the sun reaches {(shade_ <= 0.5).mean():.1%} of the points across the AI line")
    _progress(0.232, "the scene")
    people = crowd_people(arc, meshes, tri_scene) if CROWD_FM4 and proof is None else []
    people, far = crowd_split(people, ai_xy)
    _FAR_STANDS.update(far)
    if far:
        log(rep, f"crowd: {len(far)} grandstands kept as FM1's flat spectators (race-only), the rest FM4's 3D people")
    _progress(0.25, "the scene")
    # (the scene's groups cached on their inputs: the FM1 track, the line, the scene's rays, the road map, the trees' sun and
    # the module values the code reads (_deps_key); its report lines kept with it)
    tsun = sun_vector(cfg) if cfg.get("tree_instances") else None

    def _groups():
        r_ = []
        g_, s_ = scene_groups(arc, meshes, ai_xy, r_, proof, tri_scene, tree_sun=tsun)
        return g_, s_, r_
    groups, skipped, rep_ = _memo("scenegroups", [scene_groups], _groups, data_key=None if proof is not None else _bytes_key(
        _SRC_KEY, ai_xy, tsun, [] if _ROAD_COVER is None else [_ROAD_COVER[k] for k in ("pts", "shade", "sun")]))
    rep.extend(rep_)
    for line in rep_:
        print(line)
    # test filters (FM1ENV_TEST, a comma list): "no-cards" (crowd / tree cards), "opaque" / "alpha" (one template),
    # "max=N" (the first N objects)
    test = [t for t in os.environ.get("FM1ENV_TEST", "").split(",") if t]
    if test:
        keep = OrderedDict()
        for k, v in groups.items():
            if "no-cards" in test and all(p.strip is None for p in v):
                continue
            if "opaque" in test and k[0] != "opaque" or "alpha" in test and k[0] != "alpha":
                continue
            if "lists-only" in test and not all(p.strip is None for p in v):
                continue
            keep[k] = v
        mx = next((int(t[4:]) for t in test if t.startswith("max=")), None)
        if mx is not None:
            keep = OrderedDict(list(keep.items())[:mx])
        rg = next((t[6:] for t in test if t.startswith("range=")), None)
        if rg is not None:                # range=a:b or a:b+c:d...
            items = list(keep.items())
            sel = []
            for part in rg.split("+"):
                a, b = part.split(":")
                sel += items[int(a):int(b)]
            keep = OrderedDict(sel)
        if "allalpha" in test:           # test: every group on the alpha-tested template
            merged = OrderedDict()
            for k, v in keep.items():
                merged.setdefault(("alpha",) + tuple(k[1:]), []).extend(v)
            keep = merged
        if "allopaque" in test:          # test: every group on the opaque template
            merged = OrderedDict()
            for k, v in keep.items():
                merged.setdefault(("opaque",) + tuple(k[1:]), []).extend(v)
            keep = merged
        if "dup" in test:                # test: every group twice (more objects, the same textures)
            for k, v in list(keep.items()):
                keep[(k[0], k[1], k[2], ("dup", k[3]))] = v
        log(rep, f"TEST filter {test}: {len(keep)} of {len(groups)} groups")
        groups = keep
    _progress(0.472, "atlases")
    groups, atlas_images = build_atlases(arc, groups, rep)
    _progress(0.527, "atlases")
    sharp, sharp_px = sharp_textures(cfg, arc, meshes, ai_xy, rep) if proof is None else ({}, {})
    _progress(0.547, "atlases")
    peers = {}
    if "no-datlas" not in test:
        groups, datlas_images, peers = build_diffuse_atlases(arc, groups, rep, sharp, sharp_px)
        atlas_images.update(datlas_images)
    if _ROAD_LIFT is not None:
        # (after both atlases, which pack the paint with "alpha" as it was: packing_order)
        groups = road_lift_plain(groups, rep)
    _progress(0.669, "objects")
    tmpl = {k: donor.template(k) for k, s in TEMPLATES.items() if s["donor"] == donor.env and k != "signalpha" and template_wanted(k, cfg)}
    if _ROAD_LIFT is not None and lift_gain() != 1.0:
        # the lifted templates' diffuse factor (road c0.z, roadline c1.z) at lift_gain(): their vertex colours hold 1 / the lift over it
        for k_, i_ in (("road", 2), ("roadline", 6)):
            if k_ in tmpl:
                tmpl[k_] = template_ps(tmpl[k_], {i_: lift_gain()})
    # FM1's lit signs (SIGN_GLOW): the objects with a sign on the sign lightmap; a mesh's column, the gain on the object
    sign_cols = {}
    if cfg.get("sign_glow") and proof is None:
        tmpl["signalpha"] = sign_template(donor.template("signalpha"), tmpl["alpha"])
        sign_cols = sign_columns(arc, meshes)
    for t in tmpl.values():
        t.source = donor
    anim_pieces, anim_plans = {}, {}
    if cfg.get("anim_signs") and proof is None:
        spec = TEMPLATES["film"]
        fd = Donor(spec["donor"], spec["ribbon"])
        tmpl["film"] = fd.template("film")
        tmpl["film"].source = fd
        anim_plans = anim_sign_plans(arc, meshes, fm1anim.read_anims(src.mega(), cfg["fm1"]))
        anim_pieces = take_anim_pieces(groups, anim_plans)
    if CACHE_DIR is not None:
        import inspect
        sm_code = hashlib.sha1(inspect.getsource(Donor.slot_means).encode()).hexdigest()[:12]
        means = donor.slot_means(CACHE_DIR / "slot_means" / f"{donor.env.lower()}_{donor.content_key()}_{sm_code}_"
                                 f"{_code_hash(_hf().__file__)}.json")
    else:
        means = donor.slot_means(Path(stage) / f"{donor.env.lower()}_slot_means.json")
    kept = {donor.pvs.slots[k][0] for m in range(DONOR_MODELS) for k in donor.pvs.models[m][0]}
    kept |= {donor.pvs.slots[k][0] for t in tmpl.values() for k in template_donor_slots(t.spec, t.model_rec[0])}
    tex = TextureSet(arc, donor, means, rep, first_id=max(kept) + 1)
    tex.sign_cfg = cfg
    tex.sharp = sharp
    if cfg.get("tree_instances") and proof is None:
        tex.leaf_sheets = {m.diffuse for m in meshes if m.length == 44}
    env = cfg["env"]
    ents = OrderedDict()
    objects = []
    model = DONOR_MODELS + next((int(t[7:]) for t in test if t.startswith("offset=")), 0)
    first = next(iter(groups)) if groups else None
    # the texels each opaque diffuse is used at, over all its groups (texture_cover; fill_unused in TextureSet.get)
    covers = {}
    # off: it changed nothing measurable at the player's marked spots and cost about 20 minutes a build (ledger)
    if proof is None and "fill" in test:
        by_dent = collections.defaultdict(list)
        for (tk, dent, lent, _tile), pieces in groups.items():
            if tk in ("opaque", "road") and not (isinstance(dent, tuple) and dent[0] == "solid"):
                by_dent[dent].extend(pieces)
        for dent, ps in by_dent.items():
            if isinstance(dent, tuple):
                img = atlas_images.get(dent)
                if img is None:
                    continue
                h_, w_ = img.shape[:2]
            else:
                r_ = texture_chain(arc.data(dent))
                if r_ is None:
                    continue
                w_, h_ = r_[1], r_[2]
            covers[dent] = texture_cover(ps, w_, h_)
    global _BOX_SERIAL
    tex_used = set()
    tree_light = {}
    tunnel_light = {}
    sign_light = {}
    holder = {}                         # an animated sign's FM1 mesh -> the still object it was in
    for n_group, ((tk, dent, lent, _tile), pieces) in enumerate(groups.items()):
        if n_group % 8 == 0:
            _progress(0.727 + 0.2 * n_group / len(groups), "objects")
        t = tmpl[tk]
        if "onetex" in test:            # test: every object on the first group's two textures
            dent, lent = first[1], first[2]
        dinfo = tex.get(dent, "diffuse", keep_alpha=(tk in ALPHA_TEMPLATES),
                        image=atlas_images.get(dent) if isinstance(dent, tuple) else None,
                        cover=covers.get(dent) if tk in ("opaque", "road") else None)
        # (the tree cards' ramp is made last, below, so every other texture keeps its id)
        linfo = tree_light if lent == TREE_LIGHT else tunnel_light if lent == TUNNEL_LIGHT else \
            tex.get("white", "lightmap", keep_alpha=False) if lent == LAMP_LIGHT else \
            tex.get(lent, "lightmap", keep_alpha=False, image=atlas_images.get(lent) if isinstance(lent, tuple) else None)
        # an object with a lit sign: the sign lightmap (made last too) and its gain; each piece's uv picks its column
        sign_ps = None
        if lent == LAMP_LIGHT:
            sign_ps = struct.pack(">4f", *struct.unpack(">4f", t.ps[:16])[:2], _STREET_LAMPS, 0.0) + t.ps[16:]
        if lent == "white" and any(getattr(p, "src", -1) in sign_cols for p in pieces):
            t = tmpl["signalpha"] if tk == "alpha" else t
            linfo = sign_light
            sign_ps = struct.pack(">4f", *struct.unpack(">4f", t.ps[:16])[:2], sign_gain(), 0.0) + t.ps[16:]
            for p in pieces:
                p.lm = np.full((len(p.pos), 2), sign_column_uv(sign_cols.get(getattr(p, "src", -1), SIGN_DUSK_COL)))
        parts = merge_pieces(pieces)
        if lent == TUNNEL_LIGHT or (_TUNNEL_CENTRE and all(re.match(TUNNEL_LAMP_NAME, p.name) for p in pieces)):
            parts = [part for cell in tunnel_cells(pieces) for part in merge_pieces(cell)]
        for part in parts:
            pos, nrm, uv0, lm, prim, idx, tri, names = part[:8]
            if not tri:
                # only animated signs were in it (take_anim_pieces): no object, and its number, serial and share of the
                # streets' median height (build_pvs) stay, so every other object comes out byte for byte as it was
                ghost = {"model": model, "ghost": True, "min_y": float(pos[:, 1].min()), "min": pos.min(0), "max": pos.max(0),
                         "srcs": [getattr(n, "src", -1) for n in names]}
                keep_listing(ghost, names, peers)
                objects.append(ghost)
                holder.update({n.src: ghost for n in names if n.src in anim_plans and n == anim_plans[n.src]["name"]})
                _BOX_SERIAL += 1
                model += 1
                continue
            # a name of its own per object, as FM4's are (FM1 names repeat: one per material of an object)
            name = f"FM1_{names[0][:40]}_{model:05d}"
            data, (mn, mx) = build_object(t, name, pos, nrm, uv0, lm, prim, idx, tri, part[8] if len(part) > 8 else None)
            if sign_ps is not None:
                if data.count(t.ps) < 2:
                    raise SystemExit(f"{name}: the sign constants are not in its draw blocks")
                data = data.replace(t.ps, sign_ps)
            ents[f"{env}out.{model:05d}.rmb.bin"] = data
            objects.append({"model": model, "template": tk, "built_on": t.key, "diffuse": dinfo, "lightmap": linfo,
                            "min": mn, "max": mx, "names": names, "srcs": [getattr(n, "src", -1) for n in names],
                            "tris": len(tri), "verts": len(pos)})
            if t.spec.get("white_pos"):
                # (the "roadline" template's t1: white, so lerp(c0, diffuse, t1) is FM1's paint as it is)
                objects[-1]["white"] = tex.get("white", "diffuse", keep_alpha=False)
                tex_used.add(objects[-1]["white"]["id"])
            keep_listing(objects[-1], names, peers)
            if _BAKE is not None and lm is not None:
                # (a look with lightmaps of its own: what each lightmap covers, for look_bake)
                _BAKE["geom"].append((linfo, pos, nrm, np.asarray(lm, float), tri, [str(n) for n in names]))
                _BAKE["atlas"] = atlas_images
            tex_used |= {dinfo["id"], linfo.get("id", dinfo["id"])}
            holder.update({n.src: objects[-1] for n in names if n.src in anim_plans and n == anim_plans[n.src]["name"]})
            model += 1
    if anim_plans:
        # the textures only those objects drew (the signs' own atlas pages) go; the frame sheets take their ids
        for key, info in list(tex.by_key.items()):
            if info["id"] not in tex_used:
                tex.free_ids.append(info["id"])
                del tex.by_key[key]
    if cfg.get("sky") and SKY_MODEL < len(donor.pvs.models):
        tex.sky(sky_image(cfg, donor), donor.pvs.models[SKY_MODEL][0][0])
    # the animated signs, last: an object each, on the filmstrip template
    for srci, pl in sorted(anim_plans.items()):
        t = tmpl["film"]
        q = anim_pieces[srci]
        dinfo = tex.get(pl["ent"], "diffuse", keep_alpha=False, image=pl.get("image"))
        linfo = tex.get("white", "lightmap", keep_alpha=False)
        c0 = pl["c0"]
        if sign_cols:
            # as the other lit signs: its own column by its frames' brightness, the gain as 1 + alpha x c360_0.x (FM1's
            # opaque sheets, alpha 1); the motion's constants stay
            img = pl.get("image")
            if img is None:
                r_ = texture_chain(arc.data(pl["ent"]))
                img = decode_dxt_np(r_[3][0], r_[1], r_[2], r_[0])
            lum = float((_gamma_read(np.asarray(img)[..., :3].reshape(-1, 3) / 255.0) @ np.array([0.2125, 0.7154, 0.0721])).mean())
            q.lm = np.full((len(q.pos), 2), sign_column_uv(sign_column(lum)))
            linfo = sign_light
            c0 = (sign_gain() - 1.0, *c0[1:])
        for pos, nrm, uv0, lm, prim, idx, tri, names in merge_pieces([q]):
            name = f"FM1_{names[0][:40]}_{model:05d}"
            data, (mn, mx) = build_object(t, name, pos, nrm, uv0, lm, prim, idx, tri)
            new_ps = struct.pack(">8f", *c0, *pl["c1"])
            if data.count(t.ps) < 2:
                raise SystemExit(f"{name}: the filmstrip constants are not in its draw blocks")
            data = data.replace(t.ps, new_ps)
            ents[f"{env}out.{model:05d}.rmb.bin"] = data
            objects.append({"model": model, "template": "film", "diffuse": dinfo, "lightmap": linfo, "min": mn, "max": mx,
                            "names": names, "srcs": [getattr(n, "src", -1) for n in names], "tris": len(tri),
                            "verts": len(pos), "anim": pl,
                            # listed at least where the still object it was in was (build_pvs): it stays on its building
                            "list_srcs": holder[srci].get("list_srcs", holder[srci]["srcs"]),
                            "list_min": np.minimum(mn, holder[srci].get("list_min", holder[srci]["min"])),
                            "list_max": np.maximum(mx, holder[srci].get("list_max", holder[srci]["max"]))})
            model += 1
    if anim_plans:
        log(rep, "animated signs: " + "; ".join(
            f"{pl['name']} {pl['kind'][0]} {int(pl['c0'][3])} x {int(pl['c1'][1])} step "
            f"{(pl['c0'][2] if pl['c0'][3] > 1 else pl['c1'][0]):g} s" for _s, pl in sorted(anim_plans.items())))
    if any(k[2] == TREE_LIGHT for k in groups):
        tree_light.update(tex.get(TREE_LIGHT, "lightmap", keep_alpha=False, image=tree_light_image()))
    if any(k[2] == TUNNEL_LIGHT for k in groups):
        tunnel_light.update(tex.get(TUNNEL_LIGHT, "lightmap", keep_alpha=False, image=tunnel_light_image(cfg)))
    if overhead:
        # the cars' overhead view under the tunnel's roof: pass 0 alone, nothing else draws them
        shade = tex.get(OVERHEAD_LIGHT, "lightmap", keep_alpha=False, image=overhead_light_image())
        t = tmpl["overhead"]
        for q in overhead:
            for pos, nrm, uv0, lm, prim, idx, tri, names in merge_pieces([q]):
                data, (mn, mx) = build_object(t, f"FM1_{names[0][:40]}_{model:05d}", pos, nrm, uv0, lm, prim, idx, tri)
                ents[f"{env}out.{model:05d}.rmb.bin"] = data
                objects.append({"model": model, "template": "overhead", "diffuse": shade, "lightmap": shade, "min": mn, "max": mx,
                                "names": [], "srcs": [], "tris": len(tri), "verts": len(pos)})
                model += 1
        log(rep, f"tunnel: {len(overhead)} overhead objects along the roofed line")
    if sign_cols:
        sign_light.update(tex.get(SIGN_LIGHT, "lightmap", keep_alpha=False))
        cnt = Counter(sign_cols.values())
        log(rep, f"lit signs: {len(sign_cols)} class 15 meshes on the sign lightmap, gain {sign_gain():.3f}; factors by "
                 f"column: " + ", ".join(f"{f:.2f} x{cnt[k]}" for k, f in enumerate(sign_factors()) if cnt[k])
                 + f"; objects on it {sum(1 for o in objects if o.get('lightmap') is sign_light)}, of them alpha-cut "
                   f"{sum(1 for o in objects if o.get('built_on') == 'signalpha')}")
    for info in tex.by_key.values():
        ents.update(info["files"])
    # a building is listed as one: each object counts as big as the largest building it holds a
    # piece of (a raised sign block or a tower's crown listed without the body under it floated)
    bsize = building_sizes(meshes)
    for o in objects:
        if not o.get("ghost"):
            o["bsize"] = max([bsize.get(s, 0.0) for s in o["srcs"]] or [0.0])
    # which FM1 meshes each render object holds (audits: listing, seams, pop-in), in the stage folder
    (Path(stage) / f"{env.lower()}_objects.json").write_text(json.dumps(
        [{"model": o["model"], "template": o["template"], "srcs": o["srcs"], "names": sorted(set(o["names"])),
          "min": [float(v) for v in o["min"]], "max": [float(v) for v in o["max"]]} for o in objects if not o.get("ghost")]))
    real = [o for o in objects if not o.get("ghost")]
    log(rep, f"render objects: {len(real)} (models {DONOR_MODELS}-{model - 1}), {sum(o['tris'] for o in real):,} "
             f"triangles, {sum(o['verts'] for o in real):,} vertices; templates "
             f"{dict(Counter(o['template'] for o in real))}")
    log(rep, f"textures: {len(tex.by_key)} ({dict(tex.stats)}), "
             f"{sum(i['bytes'] for i in tex.by_key.values()) / 2 ** 20:.1f} MB as BIX1 pairs")
    return ents, objects, tex, tmpl, skipped, ai_xy, people


# Visibility lists (build_pvs): an object is listed where it comes within REACH_BASE + REACH_PER_M x
# its size (m, at most REACH_MAX) of the section's line points; at most MAX_SECTION_MODELS models a
# section (FM4 draws none past about 1); streamed slots up to MAX_SECTION_SLOTS. The first pass's 150 +
# 8 x size (600) with 640 models a section cut 180-290 objects within 100-200 m of most sections: large
# buildings popped in. With the diffuse atlases (build_diffuse_atlases: 2,565 -> about 1,560 objects)
# and the look-ahead, every section's candidates fit under the cap but a few (at most about 1,000).
REACH_BASE, REACH_PER_M, REACH_MAX = 150.0, 8.0, 800.0
TOP_WEIGHT = 0.75             # metres of height over the street that count as a metre of size (build_pvs)
MAX_SECTION_MODELS, MAX_SECTION_SLOTS = 960, 1000
# placed objects (an object's "places": one model drawn at many spots by instance records of their own, as FM4's
# Nordschleife draws its 5,876 trees from 59 models): the cap is on a section's distinct models (MAX_SECTION_MODELS) and
# its instances (FM4's own sections list up to 2,068; fm3env's builds 1,800, boot-checked)
MAX_SECTION_INSTANCES = 1800
STREAM_AHEAD = 2               # sections whose listed textures a section streams too (build_pvs)


def building_key(name):
    """The building an FM1 mesh belongs to, from its name: `bldg_s4_l25_signtop` and `bldg_s4_l25` -> `s4l25`,
    `s4_r38_signs_anim` -> `s4r38`, `s3l10_int` -> `s3l10`; other names without their part suffixes."""
    n = name.lower()
    m = re.search(r"s(\d+)_?([lr]x?)(\d+)", n)
    if m:
        return f"s{m.group(1)}{m.group(2)}{m.group(3)}"
    # other names keep their number (`building_generich21`, `terrain128`: one piece each, not all terrain as one)
    return re.sub(r"(_(int(erior)?s?|intwin|signs?|signtop|litsign|unlit|bb|anim\d|glow|top|front|back|left|right)"
                  r"\d*)+$", "", n) or n


def building_sizes(meshes):
    """{FM1 mesh index: its building's size for visibility}: the building's (building_key) largest extent, or how high
    its top stands over the street (TOP_WEIGHT), whichever is more."""
    box = {}
    key_of = {}
    ys = []
    for m in meshes:
        if m.length not in (24, 28):
            continue
        p = np.array(m.positions())
        if not len(p):
            continue
        k = building_key(m.name)
        key_of[m.index] = k
        lo, hi = p.min(0), p.max(0)
        ys.append(lo[1])
        if k in box:
            box[k] = (np.minimum(box[k][0], lo), np.maximum(box[k][1], hi))
        else:
            box[k] = (lo, hi)
    street = float(np.median(ys)) if ys else 0.0
    size = {k: max(float(np.max(hi - lo)), TOP_WEIGHT * (float(hi[1]) - street)) for k, (lo, hi) in box.items()}
    return {i: size[k] for i, k in key_of.items()}


FM1_VIS_NET = 60.0      # the safety net round FM1's own lists (build_pvs), m
# how far past a section FM1's cells count for its list: 100 m (two sections), so what comes into view round a bend
# is listed before the camera turns to it (buildings popped in at the corner onto the back straight)
FM1_VIS_AHEAD = 100.0


TEX_HOLD = 8.0          # tex_hysteresis: a slot the section before streamed counts its weight this many times
TEX_NEAR_M = 60.0       # tex_hysteresis's second tier: objects whose listing box is this near the section
SIGHT_MIN_ANGLE = 0.0025  # build_pvs "sight": listed past its reach while its size over its distance is at least this
                          # (about 3 pixels of a 1440-pixel-high view at FM4's chase camera)


def tex_hysteresis(sections, stats, demand, slot_bytes, models, keep, donor_streamed, cap_mb, max_slots, rep):
    """The sections' streamed slots made again in lap order with hysteresis (build_pvs, objects carrying "tex_first"):
    the sky's first, then each slot the section's objects use by (tier, weight) - tier -1 the "tex_lead" objects', 0
    the tex_first objects', 1 within TEX_NEAR_M, 2 the rest (or an object's own "tex_tier"); with "tex_fair" a tie in the weight goes to the slot
    whose nearest such object is nearer the section's points, then to the one costing fewer bytes a listed model
    that uses it - a slot the section before streamed counting TEX_HOLD times its weight, so a slot near the
    cap's edge keeps its place instead of dropping out for a section and coming back (FM4 then draws the donor's
    stand-in tile, and an alpha-tested one tests away). Two passes round the lap (the first only seeds the second's
    start), so the result does not depend on where the lap begins."""
    n = len(sections)
    cap = cap_mb * 2 ** 20
    sky = list(models[SKY_MODEL][0])
    out = [None] * n
    prev = set()
    for p in range(2):
        for j in range(n):
            dem = demand[j]
            # (a demand of four - build_pvs, objects carrying "tex_fair" - breaks a tie in the weight by its own two
            # last figures before the slot number)
            cand = sorted(dem, key=lambda s: (dem[s][0], dem[s][1] * (TEX_HOLD if s in prev else 1.0)) + tuple(dem[s][2:]) + (s,))
            c, tot, seen = [], 0, set()
            for s in sky + cand:
                if s in seen:
                    continue
                seen.add(s)
                if s in slot_bytes:
                    if tot + slot_bytes[s] > cap or len(c) >= max_slots:
                        continue
                    tot += slot_bytes[s]
                    c.append(s)
                elif keep[s] in donor_streamed:
                    c.append(s)
            prev = {s for s in c if s in slot_bytes}
            if p == 1:
                out[j] = (c, tot)
    for j in range(n):
        a, b = sections[j][0], sections[j][1]
        c, tot = out[j]
        sections[j] = (a, b, c, [0] * len(c))
        stats[j] = (stats[j][0], stats[j][1], len(c), tot / 2 ** 20)
    # (report) slots dropped for 1-4 sections while still used, before the section after takes them back
    churn = 0
    st = [set(s[2]) for s in sections]
    for j in range(n):
        for s in demand[j]:
            if s in slot_bytes and s in st[j] and s not in st[(j + 1) % n] and s in demand[(j + 1) % n]:
                churn += any(s in st[(j + d) % n] for d in range(2, 6))
    log(rep, f".pvs textures: tiers (near, tex_first, the rest) with hysteresis x{TEX_HOLD:g}; slots dropped for 1-4 "
             f"sections while used, then streamed again: {churn}")
    return sections, stats


def build_pvs(cfg, donor, objects, tex, tmpl, ai_xy, rep, cap_mb=100.0, max_models=640, max_slots=640,
              fm1_cells=None, n_real=None, lm_map=None, sky_key=("sky",), max_instances=MAX_SECTION_INSTANCES,
              sight=None, sight_mb=0.0):
    """FM1's track as FM4's visibility file: the donor's header, models 0-8 (cone, sun, flare, empty, domes) and their
    slots, FM1's objects as world-space instances, one section per 50 m of the AI line. `n_real`: a closed point-to-point
    line's own waypoints (cfg "open_line"); its generated ones after them list nothing. `lm_map` {lightmap id: texture
    info}, `sky_key`: another look's lightmaps and sky (cfg "look2": the same objects drawn with other textures).
    A placed object (o["places"]: {"R" (n, 9), "pos" (n, 3), "near" (n,), "reach" (n,)} in FM4's instance frame; its
    min / max its model's own box) is one model drawn by n instance records (place_records), each listed by its own box
    and band; a section then lists at most max_models distinct models and max_instances instances."""
    lm_map = lm_map or {}
    D = donor.pvs
    out = PvsFile(donor.pvs_bytes)
    # (objects left with no triangles keep their numbers as empty models, build_scene; the signs' effect name is its own
    # donor's; neither those nor the signs count in the street's median height, so nothing else's size changes)
    # (placed objects' boxes are their models' own, in the model's frame: not counted either)
    street_ys = [o["min_y"] if o.get("ghost") else o["min"][1] for o in objects if o.get("template") != "film"
                 and "places" not in o]
    objects = [o for o in objects if not o.get("ghost")]
    placed = any("places" in o for o in objects)
    if placed and fm1_cells is not None:
        raise ValueError("build_pvs: placed objects with FM1's own visibility cells")
    shader_of = lambda t: t.source.pvs.shaders[t.model_rec[1][0]]
    # texture slots: the donor's the kept models and the templates' shared positions use, then FM1's
    keep = []
    for m in range(DONOR_MODELS):
        keep += D.models[m][0]
    for t in tmpl.values():
        keep += template_donor_slots(t.spec, t.model_rec[0])
    keep = list(dict.fromkeys(keep))
    slot_map = {k: i for i, k in enumerate(keep)}
    slots = [D.slots[k] for k in keep]
    tex_slot = {}
    for info in tex.by_key.values():
        tex_slot[info["id"]] = len(slots)
        slots.append(info["slot"])
    # shaders: the names the kept models and the templates use, sorted as FM4's lists are
    need = {D.shaders[s] for m in range(DONOR_MODELS) for s in D.models[m][1]}
    need |= {shader_of(t) for t in tmpl.values()}
    shaders = sorted(need, key=lambda s: s.lower())
    sh_index = {s: i for i, s in enumerate(shaders)}
    models = []
    for m in range(DONOR_MODELS):
        tx, sh, mat, ext = D.models[m]
        txs = [slot_map[k] for k in tx]
        if m == SKY_MODEL and sky_key in tex.by_key:
            txs = [tex_slot[tex.by_key[sky_key]["id"]]]      # the generated dusk sky (sky_image)
        models.append((txs, [sh_index[D.shaders[s]] for s in sh], mat, ext))
    instances = []
    obj_inst = []
    place_box = []                  # a placed object's world boxes (place_records), None for the others
    if objects and objects[0]["model"] > len(models):
        # (test) unused model numbers before FM1's: empty records, as the donor's own models 3-6
        empty = D.models[3]
        while len(models) < objects[0]["model"]:
            models.append(([], [], empty[2], empty[3]))
    # the donor's crowd-object instance (OBJ_*_crowd* by name), the record far crowds take
    crowd_inst = None
    for k_, rec_ in enumerate(D.instances):
        if not struct.unpack_from(">H", rec_, 4)[0] & INST_MOVING:
            continue
        mdl = inst_model(rec_)
        try:
            nm = tm.parse(donor.obj(mdl))[0]["name"] if donor.has(donor.obj_name(mdl)) else ""
        except Exception:
            nm = ""
        if re.search(r"^OBJ_.*crowd", nm, re.I):
            crowd_inst = rec_
            break
    for o in objects:
        t = tmpl[o.get("built_on", o["template"])]
        while len(models) < o["model"]:
            models.append(([], [], D.models[3][2], D.models[3][3]))
        lid = lm_map.get(o["lightmap"]["id"], o["lightmap"])["id"]
        if not t.spec.get("lightmap_pos"):
            tx = [tex_slot[o["diffuse"]["id"]], tex_slot[lid]] + [slot_map[k] for k in t.model_rec[0][2:]]
        else:
            # (the "roadline" template: diffuse, white, lightmap, then the donor's own, as its samplers read them)
            tx = [slot_map[k] if j >= t.spec["donor_from"] else None for j, k in enumerate(t.model_rec[0])]
            tx[0], tx[t.spec["lightmap_pos"]] = tex_slot[o["diffuse"]["id"]], tex_slot[lid]
            for j in t.spec.get("white_pos", ()):
                tx[j] = tex_slot[o["white"]["id"]]
        if t.spec.get("pass0_only"):
            tx = [tex_slot[lid]] * 5
        c = (o["min"] + o["max"]) / 2
        h = (o["max"] - o["min"]) / 2
        mat = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, float(c[0]), float(c[1]), float(c[2]), 1)
        models.append((tx, [sh_index[shader_of(t)]], mat, (float(h[0]), float(h[1]), float(h[2]), 0.0)))
        obj_inst.append(len(instances))
        far_crowd = bool(_FAR_STANDS) and any(s in _FAR_STANDS for s in o.get("srcs", []))
        if far_crowd and crowd_inst is not None:
            # a flat far crowd: the donor's own crowd-object instance record (Suzuka's OBJ_Suzuka_crowds: flag word
            # 0x8214, the 0x8000 bit FM4 gives its crowds, flags and camera flashes - race dressing [I])
            rec = bytearray(set_inst(crowd_inst, o["model"]))
        else:
            rec = bytearray(set_inst(t.inst_rec, o["model"], -1.0))
            # instance flag 0x8000: FM4 sets it only on its crowds and a few moving instances a track (flags, camera
            # flashes, 0-135 per track). FM1's objects are static: cleared, whatever the template's instance has
            struct.pack_into(">H", rec, 4, struct.unpack_from(">H", rec, 4)[0] & ~INST_MOVING & 0xFFFF)
        if "places" in o:
            # a placed object: its model (its own frame, the box above) drawn at each place by a record of its own
            pl = o["places"]
            n_pl = len(pl["pos"])
            recs, boxes = place_records(bytes(rec), np.full(n_pl, o["model"]), pl["R"], pl["pos"],
                                        np.tile(np.asarray(o["min"], np.float64), (n_pl, 1)),
                                        np.tile(np.asarray(o["max"], np.float64), (n_pl, 1)))
            place_box.append(boxes)
            instances.extend(bytes(r_) for r_ in recs)
            continue
        place_box.append(None)
        instances.append(bytes(rec))
    if len(instances) + 2 > 0xFFFF:
        raise ValueError(f"build_pvs: {len(instances):,} instances (a section lists them as u16)")
    # the sky dome: instances of its own after all the others, named only by the .pvs sky lists and never
    # listed in a section, as FM4's own tracks have it (Suzuka: instances 3347 / 3348, the last two). Listed
    # in every section (the first builds), the game drew the dome from its sky lists while loading before
    # its draw buffers were patched (the GPU ran its IM_LOAD placeholders) once the track had about 1,000
    # objects [an instrumented scratch DLL logged the unpatched buffer: Skydome pass 2 / 5, 656 indices]
    sky_inst = None
    if SKY_MODEL in donor.inst_of:
        sky_inst = len(instances)
        instances.append(set_inst(D.instances[donor.inst_of[SKY_MODEL]], SKY_MODEL))
        instances.append(set_inst(D.instances[donor.inst_of[SKY_MODEL]], SKY_MODEL))
    # sections: one per 50 m of the AI line (AI frame; render z = -AI y)
    seg = np.linalg.norm(np.diff(np.vstack([ai_xy, ai_xy[:1]]), axis=0), axis=1)
    acc = np.concatenate([[0.0], np.cumsum(seg)])
    lap = acc[-1]
    loop = np.vstack([ai_xy, ai_xy[:1]])

    def at(s):
        s = s % lap
        i = min(max(int(np.searchsorted(acc, s)), 1), len(loop) - 1)
        f = (s - acc[i - 1]) / max(acc[i] - acc[i - 1], 1e-9)
        return loop[i - 1] + f * (loop[i] - loop[i - 1])
    n_sec = int(math.ceil(lap / 50.0))
    lo = np.array([[o.get("list_min", o["min"])[0], -o.get("list_max", o["max"])[2]] for o in objects])
    hi = np.array([[o.get("list_max", o["max"])[0], -o.get("list_min", o["min"])[2]] for o in objects])
    # an object's size for visibility: its largest extent, or how high its top stands over the street (a sign
    # block on a roof is seen far down a straight, the building beyond the start line popped in at about 250 m)
    street = float(np.median(street_ys))
    size = np.array([max(float(np.max(o["max"] - o["min"])), TOP_WEIGHT * (float(o["max"][1]) - street),
                         o.get("bsize", 0.0)) for o in objects])
    reach = np.clip(REACH_BASE + REACH_PER_M * size, REACH_BASE, REACH_MAX)
    # (an object's own listing band when its builder gives one, o["reach"] / o["near"] m: distance LODs listed by distance;
    # absent on the FM1 tracks, whose lists stay as they were)
    reach = np.array([o.get("reach", r) for o, r in zip(objects, reach)])
    near = np.array([o.get("near", 0.0) for o in objects])
    imp = np.array([o.get("bsize") or s for o, s in zip(objects, size)])
    obj_src = [{s for s in o.get("list_srcs", o.get("srcs", [])) if s >= 0} for o in objects]
    obj_int = [bool(o.get("names")) and all(re.search(r"int(win|erior)?s?(\d|_|$)", str(n).lower()) for n in o["names"])
               for o in objects]
    # (cfg "sharp_signs") rooms packed in one object with something else stay listed with their building
    obj_rooms = [{building_key(str(n)) for n in o.get("names", []) if getattr(n, "src", -1) >= 0
                  and re.search(r"int(win|erior)?s?(\d|_|$)", str(n).lower())} if cfg.get("sharp_signs") else set() for o in objects]
    n_wp = len(ai_xy) if n_real is None else n_real
    if fm1_cells is not None:
        fm1_wpc = -(-n_wp // len(fm1_cells))
    bid = {}
    obj_bld = [sorted({bid.setdefault(building_key(str(n)), len(bid)) for n in o.get("names", [])
                       if getattr(n, "src", -1) >= 0}) for o in objects]
    land = {b_: [k for k in range(len(objects)) if bid.get(b_) in obj_bld[k]] for b_ in LANDMARK_WHOLE if b_ in bid}
    # what a section lists: units, an object's one instance, or each place of a placed object with its own box, size and
    # band (its "places": near / reach); without placed objects the units are the objects, as before
    uo = np.arange(len(objects))
    unit_inst = list(obj_inst)
    unit_model = [o["model"] for o in objects]
    if placed:
        ul, uh, us, ur, un, ui, uo_, uins, umod = [], [], [], [], [], [], [], [], []
        for k, o in enumerate(objects):
            bx = place_box[k]
            if bx is None:
                ul.append(lo[k:k + 1]), uh.append(hi[k:k + 1]), us.append(size[k:k + 1]), ur.append(reach[k:k + 1])
                un.append(near[k:k + 1]), ui.append(imp[k:k + 1]), uo_.append([k]), uins.append([obj_inst[k]])
                umod.append([o["model"]])
                continue
            n_pl = len(bx)
            ul.append(np.c_[bx[:, 0], -bx[:, 5]]), uh.append(np.c_[bx[:, 3], -bx[:, 2]])
            sz = np.maximum(np.max(bx[:, 3:] - bx[:, :3], axis=1), TOP_WEIGHT * (bx[:, 4] - street))
            sz = np.maximum(sz, o.get("bsize", 0.0))
            us.append(sz), ui.append(np.full(n_pl, o["bsize"]) if o.get("bsize") else sz)
            ur.append(np.asarray(o["places"]["reach"], np.float64)), un.append(np.asarray(o["places"]["near"], np.float64))
            uo_.append(np.full(n_pl, k)), uins.append(range(obj_inst[k], obj_inst[k] + n_pl)), umod.append([o["model"]] * n_pl)
        lo, hi, size, reach, near, imp = (np.concatenate(v) for v in (ul, uh, us, ur, un, ui))
        uo = np.concatenate(uo_).astype(int)
        unit_inst = [i for v in uins for i in v]
        unit_model = [m for v in umod for m in v]
    slot_bytes = {tex_slot[i["id"]]: i["bytes"] for i in tex.by_key.values()}
    donor_streamed = {c for a, b, cc, d in D.sections for c in cc}
    sections, weights = [], []
    stats = []
    cands = []                      # (placed builds) a section's candidates before the cap: units, distinct models

    def sec_dist(j):
        # the section's own 50 m and the next section's (a look-ahead: what comes into view is listed, and its
        # textures streamed, a section early)
        pts = [at(50.0 * j + f) for f in (0.0, 25.0, 50.0, 75.0, 100.0)]
        dist = np.full(len(lo), 1e9)
        for p in pts:
            dx = np.maximum(0, np.maximum(lo[:, 0] - p[0], p[0] - hi[:, 0]))
            dy = np.maximum(0, np.maximum(lo[:, 1] - p[1], p[1] - hi[:, 1]))
            dist = np.minimum(dist, np.hypot(dx, dy))
        return dist
    # (an object's "hold": its band is the last of its LOD chain, so it is also listed in a section next to one that
    # lists it while it is past its reach there - the line's bends make a far object's distance go up and down section
    # by section, and it came and went at its far edge: the pop-in. Nothing follows that band, so nothing is drawn
    # twice. Objects without it, and every FM1 / FM3 port, list as before)
    hold = np.array([bool(objects[k].get("hold")) for k in uo]) if any(o.get("hold") for o in objects) else None
    # (an object's "fill" N: up to N sections between two that list it are filled in where it
    # is past its reach - its distance went over and back at a bend; no FM1 / FM3 port does)
    fill = np.array([int(objects[k].get("fill", 0)) for k in uo]) if any(o.get("fill") for o in objects) else None
    # (an object's "tex_first": its textures stream before every other's, and every section's streamed list is
    # kept steady (tex_hysteresis) - an alpha-tested texture left to its donor stand-in tests away, so a tree whose
    # texture lost its place for a section vanished and came back. Only objects that carry it:
    # no FM1 / FM3 port does)
    tex_first = np.array([bool(o.get("tex_first")) for o in objects]) if any(o.get("tex_first") for o in objects) else None
    # (an object's "tex_lead" n: the first n positions of its texture list - 1: its diffuse - ahead of every tex_first
    # object's textures, a tier of their own right after the sky; its other textures keep their place: f15, the
    # road's pictures, not its lightmaps. "tex_fair", with "tex_first": among the slots such objects use a tie in
    # the weight goes by the distance of the nearest of them to the section's points, then by the slot's bytes a
    # listed model that uses it, where it went to the lower slot number: the pictures made first won every tie,
    # whatever they were. Only objects that carry them: no FM1 / FM3 port does)
    tex_lead = np.array([int(o.get("tex_lead") or 0) for o in objects]) \
        if tex_first is not None and any(o.get("tex_lead") for o in objects) else None
    tex_fair = np.array([bool(o.get("tex_fair")) for o in objects]) \
        if tex_first is not None and any(o.get("tex_fair") for o in objects) else None
    # (an object's "tex_tier", a number, without "tex_first": its textures' tier in place of 1 / 2 - 0.5: after every
    # tex_first object's, ahead of the near ones; f15's far valley)
    tex_tier = np.array([float(o.get("tex_tier", -9.0)) for o in objects]) \
        if tex_first is not None and any("tex_tier" in o for o in objects) else None
    demand = []
    # (an object's "sight": metres from the line a section sees ahead (`sight`, per section the points of that line in
    # the AI frame) within which it is listed past its reach. Only objects that carry it: no FM1 / FM3 port does)
    sight_side = np.array([float(objects[k].get("sight", 0.0)) for k in uo]) \
        if sight is not None and any(o.get("sight") for o in objects) else None
    # (its size for the sight's angle: "sight_size" m when the object gives one - the height of its tallest piece - else
    # its listing size)
    sight_size = np.array([float(objects[k].get("sight_size", s_)) for k, s_ in zip(uo, size)]) \
        if sight_side is not None else None
    dist_all =[sec_dist(j) for j in range(n_sec)] if (hold is not None or fill is not None) and fm1_cells is None \
        else None
    filled = None
    if fill is not None and dist_all is not None:
        Dm = np.array(dist_all)
        B = (Dm < reach[None, :]) & (Dm >= near[None, :])
        if hold is not None:
            # (the hold's section either side first: the gaps left between two held runs are filled too)
            B = B | (hold[None, :] & (Dm >= reach[None, :]) & (np.roll(B, 1, 0) | np.roll(B, -1, 0)))
        if sight_side is not None:
            # (objects carrying "sight": also listed past their reach where they stand within that many metres of the
            # line the section sees ahead, while they cover about SIGHT_MIN_ANGLE of the view - their last LOD down a
            # straight to the end of the view; before the gap fill, which closes a crest's gaps too)
            # (a section takes them, most visible first - height over distance - while the models it lists stay within
            # `sight_mb` of geometry: vertices x 32 + triangles x 6 bytes, the builders' pool estimate; a placed
            # object's further places cost nothing once its model is listed)
            ucost = np.array([32.0 * objects[k].get("verts", 0) + 6.0 * objects[k].get("tris", 0) for k in uo])
            umod = np.asarray(unit_model)
            mcost = {}
            for u_ in range(len(uo)):
                mcost[umod[u_]] = ucost[u_]
            cap_b = sight_mb * 2 ** 20
            sight_added = 0
            for j in range(n_sec):
                if not len(sight[j]):
                    continue
                cand = np.nonzero((sight_side > 0) & (Dm[j] >= reach) & (Dm[j] >= near) & ~B[j]
                                  & (sight_size >= SIGHT_MIN_ANGLE * Dm[j]))[0]
                if not len(cand):
                    continue
                P = np.asarray(sight[j], np.float64)
                dm = np.full(len(cand), 1e9)
                for p0 in range(0, len(P), 64):
                    pp = P[p0:p0 + 64]
                    dx = np.maximum(0, np.maximum(lo[cand, 0][None, :] - pp[:, :1], pp[:, :1] - hi[cand, 0][None, :]))
                    dy = np.maximum(0, np.maximum(lo[cand, 1][None, :] - pp[:, 1:], pp[:, 1:] - hi[cand, 1][None, :]))
                    dm = np.minimum(dm, np.hypot(dx, dy).min(axis=0))
                cand = cand[dm <= sight_side[cand]]
                listed_m = set(umod[B[j]].tolist())
                spent = sum(mcost[m_] for m_ in listed_m)
                for u_ in cand[np.lexsort((cand, -sight_size[cand] / np.maximum(Dm[j][cand], 1.0)))]:
                    m_ = umod[u_]
                    extra = 0.0 if m_ in listed_m else mcost[m_]
                    if spent + extra > cap_b:
                        continue
                    spent += extra
                    listed_m.add(m_)
                    B[j, u_] = True
                    sight_added += 1
            log(rep, f".pvs sight: {sight_added:,} listings past their reach (models within {sight_mb:g} MB a section)")
        # per section, the nearest listing section before and after it (round the lap): a run of unlisted sections
        # between them of at most fill[k], all past the reach, is listed
        on3 = np.concatenate([B, B, B])
        i3 = np.arange(3 * n_sec)[:, None]
        prev = np.maximum.accumulate(np.where(on3, i3, -10 ** 9), axis=0)[n_sec:2 * n_sec] - n_sec
        nxt = np.minimum.accumulate(np.where(on3, i3, 10 ** 9)[::-1], axis=0)[::-1][n_sec:2 * n_sec] - n_sec
        gap = nxt - prev - 1
        past = Dm >= reach[None, :]
        # (the whole run must be past the reach: the run's sections counted from prev; a cumulative count of "not past")
        notp = np.concatenate([~past, ~past, ~past]).astype(np.int64).cumsum(0)
        cols = np.arange(len(reach))[None, :]
        lo_i = np.clip(prev + n_sec, 0, 3 * n_sec - 1)
        hi_i = np.clip(nxt + n_sec - 1, 0, 3 * n_sec - 1)
        run_np = notp[hi_i, cols] - notp[lo_i, cols]
        filled = B | ((~B) & (fill[None, :] > 0) & (gap <= fill[None, :]) & (prev > -10 ** 8) & (nxt < 10 ** 8)
                      & (run_np == 0))
    for j in range(n_sec):
        dist = dist_all[j] if dist_all is not None else sec_dist(j)
        if fm1_cells is not None:
            # FM1's own visibility: what FM1 draws from the section's cells, the next section's and one
            # cell each side, plus everything within FM1_VIS_NET m (FM4's chase camera, a wider view, a car off the
            # line) and the generated pieces with no FM1 mesh within reach (the 960-object cap had left the
            # Epson building out at the start line; FM1 lists about 330 objects a section)
            wps = np.nonzero((acc[:-1] - 50.0 * j) % lap <= 50.0 + FM1_VIS_AHEAD)[0]
            wps = wps[wps < n_wp]
            cells = {(int(w) // fm1_wpc + r) % len(fm1_cells) for w in wps for r in (-1, 0, 1)}
            seen_m = set().union(*(fm1_cells[c] for c in cells))
            vis = np.nonzero([(not obj_src[k].isdisjoint(seen_m)) or dist[k] < FM1_VIS_NET
                              or (not obj_src[k] and dist[k] < reach[k]) for k in range(len(objects))])[0]
            # the rooms behind a listed building's windows are listed with it: FM1 may list a facade from a section but
            # not its rooms,
            # and the sky showed through the windows where the rooms were left out (F10 11643 s4_rx2_bldg)
            blds = {b_ for k in vis for b_ in obj_bld[k]}
            vis = np.array(sorted(set(vis.tolist()) | {k for k in range(len(objects)) if obj_int[k]
                                                       and obj_bld[k] and not blds.isdisjoint(obj_bld[k])}
                                  | {k for k in range(len(objects)) if obj_rooms[k] and any(bid.get(b_) in blds for b_ in obj_rooms[k])}), int)
            # a landmark tower (LANDMARK_WHOLE, objects of its own): whole exactly where FM1's lists hold any of its
            # meshes, and in no other section (not by the 60 m net either). FM1 shows s7_l3 down the street at lap
            # 00:45 and not at all from the back straight (the player's FM1 footage)
            for ks in land.values():
                fm1_has = not set().union(*(obj_src[k] for k in ks)).isdisjoint(seen_m)
                rest = set(vis.tolist()) - set(ks)
                vis = np.array(sorted(rest | set(ks) if fm1_has else rest), int)
        elif filled is not None:
            vis = np.nonzero(filled[j])[0]
        elif dist_all is not None:
            base = lambda q: (dist_all[q % n_sec] < reach) & (dist_all[q % n_sec] >= near)
            vis = np.nonzero(base(j) | (hold & (dist >= reach) & (base(j - 1) | base(j + 1))))[0]
        else:
            vis = np.nonzero((dist < reach) & (dist >= near))[0]
        if n_real is not None and not ((acc[:n_real] - 50.0 * j) % lap <= 50.0 + FM1_VIS_AHEAD).any():
            # a section of the generated closing path alone: nobody drives there, nothing listed
            vis = np.zeros(0, int)
        maxm = int(os.environ.get("FM1ENV_LISTMAX", "0"))
        if maxm:                       # (test) list only models up to this number
            vis = np.array([k for k in vis if unit_model[k] <= maxm], dtype=int)
        # most important first (near and big): a section's list in that order, so whatever the game leaves undrawn
        # from the end of a long list is the smallest and farthest
        # importance: the largest building an object holds a piece of (an object merged over a whole tile is no more
        # important than what it holds), over its distance
        score = imp[vis] / np.maximum(dist[vis], 5.0)
        # a building is kept or cut as one: each object ranks as its best-ranked building, the objects of one
        # building next to each other (cut by the cap, part of the Epson building drew without its facade)
        best = {}
        for q, k in enumerate(vis):
            for b_ in obj_bld[uo[k]]:
                best[b_] = max(best.get(b_, 0.0), score[q])
        rank_ = np.array([max([best[b_] for b_ in obj_bld[uo[k]]] or [score[q]]) for q, k in enumerate(vis)])
        grp = np.array([min(obj_bld[uo[k]]) if obj_bld[uo[k]] else -1 - k for k in vis])
        if placed:
            # the cap on models and on instances: down the ranked list, a unit kept while its model is already listed or
            # there is room for one more model, until the instances are full
            keep_q, mods = [], set()
            cands.append((len(vis), len({unit_model[k] for k in vis})))
            for q in np.lexsort((grp, -rank_)):
                m_ = unit_model[vis[q]]
                if m_ not in mods:
                    if len(mods) >= max_models:
                        continue
                    mods.add(m_)
                keep_q.append(q)
                if len(keep_q) >= max_instances:
                    break
            vis = vis[np.array(keep_q, int)]
        else:
            vis = vis[np.lexsort((grp, -rank_))[:max_models]]
        if os.environ.get("FM1ENV_LISTORDER") == "index":     # (test) the first builds' order
            vis.sort()
        a = [unit_inst[k] for k in vis]
        b = list(dict.fromkeys(inst_model(instances[i]) for i in a))
        w = [int(max(4000 if dist[k] < 60 else 50, min(57600, 57600 * min(1.0, (1.5 * size[k] / max(dist[k], 1.0)) ** 2))))
             for k in vis]
        # streamed: every slot of the listed models (the kept donor slots as the donor streams them), by weight
        order = sorted(range(len(vis)), key=lambda q: -w[q])
        if tex_first is not None:
            # (objects carrying "tex_first": a slot's place in the order is its tier - the tex_first objects', those
            # within TEX_NEAR_M, the rest - then its weight; the section's list is made again below with hysteresis)
            dem = {}
            fair_d, fair_m = {}, {}
            for q in order:
                tier = 0 if tex_first[uo[vis[q]]] else (1 if dist[vis[q]] < TEX_NEAR_M else 2)
                if tex_tier is not None and tier and tex_tier[uo[vis[q]]] > -9.0:
                    tier = float(tex_tier[uo[vis[q]]])
                lead = int(tex_lead[uo[vis[q]]]) if tex_lead is not None else 0
                for pos_, s in enumerate(models[unit_model[vis[q]]][0]):
                    if (-1 if pos_ < lead else tier, -w[q]) < dem.get(s, (9, 0)):
                        dem[s] = (-1 if pos_ < lead else tier, -w[q])
                    if tex_fair is not None:
                        fair_m.setdefault(s, set()).add(unit_model[vis[q]])
                        if tex_fair[uo[vis[q]]]:
                            fair_d[s] = min(fair_d.get(s, 1e9), float(dist[vis[q]]))
            if tex_fair is not None:
                dem = {s: v + ((fair_d[s], slot_bytes.get(s, 0) / len(fair_m[s])) if s in fair_d else (0.0, 0.0))
                       for s, v in dem.items()}
            demand.append(dem)
        c, tot = [], 0
        seen = set()
        for mi in [SKY_MODEL] + [unit_model[vis[q]] for q in order]:
            for s in models[mi][0]:
                if s in seen:
                    continue
                seen.add(s)
                if s in slot_bytes:
                    if tot + slot_bytes[s] > cap_mb * 2 ** 20 or len(c) >= max_slots:
                        continue
                    tot += slot_bytes[s]
                    c.append(s)
                elif keep[s] in donor_streamed:
                    c.append(s)
        sections.append((a, b, c, [0] * len(c)))
        weights.append(w)
        stats.append((len(a), len(b), len(c), tot / 2 ** 20))
    if tex_first is not None:
        sections, stats = tex_hysteresis(sections, stats, demand, slot_bytes, models, keep, donor_streamed, cap_mb,
                                         max_slots, rep)
    # streaming look-ahead: a section also streams the textures the next STREAM_AHEAD sections list (nearest section
    # first, within the caps), so a stretch's textures load over the 100-150 m before it rather than all at once on
    # arrival [the back straight's brick building drew a stand-in texture as the car reached it; entering that
    # stretch had added 7-10 MB in one 50 m step]
    own = [list(s[2]) for s in sections]
    for j in range(n_sec):
        c = list(own[j])
        have = set(c)
        tot = sum(slot_bytes.get(s, 0) for s in c)
        for k in range(1, STREAM_AHEAD + 1):
            for s in own[(j + k) % n_sec]:
                if s in have or len(c) >= max_slots:
                    continue
                if s in slot_bytes and tot + slot_bytes[s] > cap_mb * 2 ** 20:
                    continue
                tot += slot_bytes.get(s, 0)
                have.add(s)
                c.append(s)
        a, b = sections[j][0], sections[j][1]
        sections[j] = (a, b, c, [0] * len(c))
        stats[j] = (stats[j][0], stats[j][1], len(c), tot / 2 ** 20)
    out.sections = sections
    out.slots = slots
    out.shaders = shaders
    out.instances = instances
    out.models = models
    out.sky = ([[0xFFFF, sky_inst, sky_inst + 1], [0xFFFF, SKY_MODEL, SKY_MODEL], [SKY_MODEL]] if sky_inst is not None
               else D.sky)
    out.env_instances = []
    out.stem = f"{cfg['env']}out".encode("latin-1")
    out.strings = []
    out.weights = weights
    xover = int(os.environ.get("FM1ENV_PVSX", "0"))
    if xover:
        out.x = xover
    data = out.to_bytes()
    PvsFile(data)
    st = np.array(stats)
    log(rep, f".pvs: {n_sec} sections (50 m of the {lap:,.0f} m AI line), {len(instances)} instances, {len(models)} models, "
             f"{len(slots)} texture slots, {len(shaders)} shaders; per section max {int(st[:, 0].max())} instances / "
             f"{int(st[:, 1].max())} models / {int(st[:, 2].max())} streamed slots, streamed MB max {st[:, 3].max():.1f} "
             f"mean {st[:, 3].mean():.1f} (cap {cap_mb:g}); the busiest: "
             + ", ".join(f"{int(k) * 50}-{int(k) * 50 + 50} m {st[k, 3]:.1f} MB" for k in np.argsort(-st[:, 3], kind="stable")[:5]))
    if cands:
        cu = np.array(cands)
        over = (cu[:, 1] > max_models) | (cu[:, 0] > max_instances)
        log(rep, f"placed: candidates a section p50 {int(np.median(cu[:, 0]))} instances / {int(np.median(cu[:, 1]))} models, "
                 f"max {int(cu[:, 0].max())} / {int(cu[:, 1].max())}; over a cap ({max_models} models, {max_instances} "
                 f"instances) {int(over.sum())} of {len(cu)} sections, units cut there {int((cu[:, 0] - st[:, 0])[over].sum())} "
                 f"(at most {int((cu[:, 0] - st[:, 0]).max())} a section)")
    return data, shaders


# -- collision -------------------------------------------------------------------------------------------------
# FM1's surface kinds are FM4's numbers [V]: on both games kind 0 lies under the AI line
# (Tsukuba 45 % of its kind-0 triangles within 3 m of the line, Tokyo 70 %), kinds 3, 4, 9, 11, 19 are steep (walls,
# barriers: |n.y| < 0.5 on every triangle), 6 and 20 flat and off the line. Identity until the player's drive says
# otherwise.
SURFACE_KINDS = {}


def pack_normal3(n):
    """Xbox NORMPACKED3 (11:11:10) of a unit vector (x, y, z)."""
    def q(v, bits):
        m = (1 << (bits - 1)) - 1
        return int(round(max(-1.0, min(1.0, v)) * m)) & ((1 << bits) - 1)
    return q(n[0], 11) | (q(n[1], 11) << 11) | (q(n[2], 10) << 22)


def fm1_col_cells(data):
    """FM1's .col (little-endian; vertices 16 bytes: float3 + NaN; triangles 28: u32 kind, 3 vertex offsets, float3
    normal) read per cell: [{idx, grid, dims, rect, V [(x, height, z)], T [(kind, [3 vertex numbers], normal)], subs
    (the 144 sub-cell lists of triangle numbers; None = empty)}]. A cell is its grid square (header 0x34: 100 m) grown
    by the margin (8 m) on each side (rect: x0, z0, x1, z1, the sub-cell size 10 m twice and its inverse twice); a
    triangle is in every cell, and every 10 m sub-cell of it (row-major from the rect's low corner, x fastest), whose
    square it overlaps [V: the 10,084 distinct triangles of a 113-cell FM1 file put back by a 2-D separating-axis test
    give its cells and sub-cell lists exactly; cells only where a triangle is, in grid order; a cell's vertices in the
    order its triangles first use them]."""
    L = lambda fmt, o: struct.unpack_from("<" + fmt, data, o)
    cells = []
    for k in range(L("I", 0x4C)[0]):
        off, idx, grid, _off2, _size, _z = L("6I", 0x54 + 24 * k)
        nv, nt, vo, to = L("4I", off)
        h = L("16I", off)
        T = []
        for t in range(nt):
            q = off + to + 28 * t
            T.append((struct.unpack_from(">H", data, q)[0], [(o - vo) // 16 for o in L("3I", q + 4)], L("3f", q + 16)))
        subs = []
        for o in L("144I", off + to + 28 * nt):
            subs.append(list(L(f"{L('H', off + o)[0]}H", off + o + 2)) if o else None)
        cells.append({"idx": idx, "grid": grid, "dims": (h[4], h[5]), "rect": L("8f", off + 24),
                      "V": [L("3f", off + vo + 16 * v) for v in range(nv)], "T": T, "subs": subs})
    return cells


def write_col4(data, cells, grid=None):
    """FM4's .col (big-endian; vertices 32: float3, u32 0, the vertex normal NORMPACKED3 in (x, z, height) order, 12
    bytes 0; triangles 32: u16 kind, u16 0, 3 vertex offsets, float3 normal, u32 0; per cell the 12 x 12 sub-grid: 144
    offsets, u16 lists: count, triangle numbers) of `cells` (fm1_col_cells' form), the header FM1's (`data`)
    byte-swapped, its grid (cols, rows, x0, z0, x1, z1) replaced by `grid` when given [V: Tsukuba / Suzuka / FM3 New
    York; FM4's vertex word = the normal of the triangles using the vertex, 11:11:10 as (x, AI y, height): flat ground
    0x7FBF2801 -> (0.00, -0.03, 1.00)]. Returns (bytes, triangle count, Counter of FM1's kinds)."""
    L = lambda fmt, o: struct.unpack_from("<" + fmt, data, o)
    cols, rows, *bounds = grid if grid is not None else (*L("2I", 0), *L("4f", 8))
    ncell = len(cells)
    head = bytearray(0x54)
    struct.pack_into(">2I4f", head, 0, cols, rows, *bounds)
    head[0x18:0x20] = data[0x18:0x20]                 # as FM4 keeps them (not byte-swapped: FM4's own read 0000c842)
    struct.pack_into(">2f", head, 0x20, *L("2f", 0x20))
    struct.pack_into(">I", head, 0x2C, L("I", 0x2C)[0])
    struct.pack_into(">I", head, 0x30, 0xABCD1234)
    struct.pack_into(">4f", head, 0x34, *L("4f", 0x34))
    head[0x44:0x4C] = data[0x44:0x4C]                 # as FM4 keeps them (00002041 on FM4's and FM1's)
    struct.pack_into(">2I", head, 0x4C, ncell, 0x54)
    table_end = 0x54 + 24 * ncell
    first = (table_end + 2047) // 2048 * 2048
    blobs = []
    kinds = Counter()
    ntri = 0
    for c in cells:
        V, T = c["V"], c["T"]
        nv, nt = len(V), len(T)
        acc = [[0.0, 0.0, 0.0] for _ in range(nv)]
        for kind, vs, nrm in T:
            for v in vs:
                for k in range(3):
                    acc[v][k] += nrm[k]
            kinds[kind] += 1
        ntri += nt
        nvo, nto = 64, 64 + 32 * nv
        tri_end = nto + 32 * nt
        cell = bytearray(struct.pack(">4I", nv, nt, nvo, nto) + struct.pack(">2I", *c["dims"])
                         + struct.pack(">8f", *c["rect"]) + struct.pack(">2I", tri_end, 0))
        for v, p in enumerate(V):
            a = acc[v]
            ln = math.sqrt(a[0] ** 2 + a[1] ** 2 + a[2] ** 2) or 1.0
            n = (a[0] / ln, a[2] / ln, a[1] / ln)          # (x, z = AI y, height)
            cell += struct.pack(">3fII3I", *p, 0, pack_normal3(n), 0, 0, 0)
        for kind, vs, nrm in T:
            cell += struct.pack(">HH3I3fI", SURFACE_KINDS.get(kind, kind), 0, *(nvo + 32 * v for v in vs), *nrm, 0)
        # the sub-grid: 144 offsets (0 = empty), then the lists
        lists = bytearray()
        new_offs = []
        base = tri_end + 4 * 144
        for items in c["subs"]:
            if items is None:
                new_offs.append(0)
                continue
            new_offs.append(base + len(lists))
            lists += struct.pack(f">H{len(items)}H", len(items), *items)
        cell += struct.pack(">144I", *new_offs) + lists
        size = (len(cell) + 2047) // 2048 * 2048
        blobs.append((c["idx"], c["grid"], bytes(cell) + bytes(size - len(cell))))
    out = bytearray(head) + bytes(first - 0x54)
    table = []
    for idx, g, cell in blobs:
        table.append(struct.pack(">6I", len(out), idx, g, len(out), len(cell), 0))
        out += cell
    out[0x54:table_end] = b"".join(table)
    struct.pack_into(">I", out, 0x28, len(out))
    return bytes(out), ntri, kinds


def convert_col(data, rep, line=None, edges=None):
    """FM1's .col in FM4's form (fm1_col_cells, write_col4): the cells, sub-grids and header as they are. With `line`
    (a point-to-point route's closed line, cfg "open_line": open_line_col) the line's blocking walls out and a road
    floor with edge walls added wherever the line has no ground under it. With `edges` (cfg "edge_no_penalty":
    edge_no_penalty) the road past the line's edge out to the walls on no-penalty surfaces."""
    cells, grid = fm1_col_cells(data), None
    if line is not None:
        cells, grid = open_line_col(data, cells, line, rep)
    if edges is not None:
        cells = edge_no_penalty(cells, edges, rep)
    out, ntri, kinds = write_col4(data, cells, grid)
    cols, rows = grid[:2] if grid is not None else struct.unpack_from("<2I", data, 0)
    log(rep, f"collision: {len(cells)} cells ({cols} x {rows} grid), {ntri} triangles, kinds {dict(kinds.most_common())} "
             f"(FM1's numbers are FM4's); {len(out):,} bytes")
    return out


# -- collision under a point-to-point route's closed line (cfg "open_line") ----------------------------------------
# FM4 drives every car on round the closed AI line after the flag (its own stages are parts of closed laps with road all
# the way round); an FM1 route's road ends a little past its finish, and its closing path (closing_path) is new. So the
# line gets a floor wherever no FM1 ground lies under it, with a steep wall along each edge, and FM1's walls across the
# line (the cap at the road's end) come out. Nothing of it is drawn.
ROAD_KIND, WALL_KIND = 0, 9  # FM1's (= FM4's) kind under its lines, and its steep walls (SURFACE_KINDS)
GROUND_TOL = 0.8             # m: ground lies under a line point within this height of it
FLOOR_SNAP = 1.0             # m: a floor vertex takes the height of FM1 ground this near the line's height under it
FLOOR_OVERLAP = 8            # waypoints the floor runs on over FM1's ground past each end of a stretch without any
FLOOR_PAST = 1.0             # m: the floor's edge past the walls
WALL_BELOW, WALL_ABOVE = 1.0, 5.0   # m: the added walls' foot and top against the line's height
LINE_PROBES = (0.5, 1.0)     # m: a steep triangle that the line, this high, passes through blocks it
PROBE_ACROSS = (-0.5, 0.0, 0.5)     # ... or the line moved across by these parts of the way to its walls
KNOT_DEV, KNOT_LEN = 0.05, 24.0     # m: floor and walls span several waypoints while they stay this near them, this long


class ColIndex:
    """Collision triangles (kinds, points (n, 3, 3) as (x, height, z = AI y), normals) on 10 m squares for queries."""

    def __init__(self, K, P, N, cell=10.0):
        self.K, self.P, self.N = np.asarray(K), np.asarray(P, float).reshape(-1, 3, 3), np.asarray(N, float).reshape(-1, 3)
        self.flat = np.abs(self.N[:, 1]) >= 0.5
        self.cell = cell
        self.bins = collections.defaultdict(list)
        lo = np.floor(self.P[:, :, [0, 2]].min(1) / cell).astype(int)
        hi = np.floor(self.P[:, :, [0, 2]].max(1) / cell).astype(int)
        for i in range(len(self.P)):
            for gx in range(lo[i, 0], hi[i, 0] + 1):
                for gz in range(lo[i, 1], hi[i, 1] + 1):
                    self.bins[(gx, gz)].append(i)

    @classmethod
    def of_col(cls, col):
        """The distinct triangles of an FM4 .col (a triangle in several cells counted once)."""
        seen = {}
        for kind, pts, nrm in read_col4(col):
            seen.setdefault((kind, pts), nrm)
        return cls([k for k, _p in seen], [p for _k, p in seen], list(seen.values()))

    def ground(self, x, z, h, tol):
        """(height, kind) of the flat triangle under (x, z) whose height there is nearest h, within tol; else None."""
        g = self.ground_at(x, z, h, tol)
        return None if g is None else (g[0], int(self.K[g[1]]))

    def ground_at(self, x, z, h, tol):
        """(height, triangle number) of the flat triangle under (x, z) whose height there is nearest h, within tol;
        else None."""
        best = None
        for i in self.bins.get((math.floor(x / self.cell), math.floor(z / self.cell)), ()):
            if not self.flat[i]:
                continue
            (ax, ah, az), (bx, bh, bz), (cx, ch, cz) = self.P[i]
            d = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz)
            if abs(d) < 1e-12:
                continue
            w1 = ((bz - cz) * (x - cx) + (cx - bx) * (z - cz)) / d
            w2 = ((cz - az) * (x - cx) + (ax - cx) * (z - cz)) / d
            w3 = 1.0 - w1 - w2
            if min(w1, w2, w3) < -1e-6:
                continue
            g = w1 * ah + w2 * bh + w3 * ch
            if abs(g - h) <= tol and (best is None or abs(g - h) < abs(best[0] - h)):
                best = (g, i)
        return best

    def crosses(self, a, b):
        """Whether the segment a -> b ((x, height, z) each) passes through a steep triangle (Moller-Trumbore over the
        steep triangles of the 10 m squares its box covers)."""
        if not hasattr(self, "_steep_bins"):
            self._steep_bins = {k: [i for i in v if not self.flat[i]] for k, v in self.bins.items()}
        cand = set()
        for gx in range(math.floor(min(a[0], b[0]) / self.cell), math.floor(max(a[0], b[0]) / self.cell) + 1):
            for gz in range(math.floor(min(a[2], b[2]) / self.cell), math.floor(max(a[2], b[2]) / self.cell) + 1):
                cand.update(self._steep_bins.get((gx, gz), ()))
        if not cand:
            return False
        T = self.P[sorted(cand)]
        d = np.asarray(b, float) - np.asarray(a, float)
        e1, e2 = T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]
        pv = np.cross(d, e2)
        det = np.einsum("ij,ij->i", pv, e1)
        ok = np.abs(det) > 1e-12
        inv = np.where(ok, 1.0 / np.where(ok, det, 1.0), 0.0)
        s = np.asarray(a, float) - T[:, 0]
        u = np.einsum("ij,ij->i", s, pv) * inv
        q = np.cross(s, e1)
        v = (q @ d) * inv
        t = np.einsum("ij,ij->i", q, e2) * inv
        return bool((ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t >= 0) & (t <= 1)).any())

    def blocks(self, line):
        """[(triangle, segment)]: the steep triangles that the closed polyline `line` ((n, 3) as (x, height, z)) passes
        through (Moller-Trumbore on each segment)."""
        A = np.asarray(line, float)
        B = np.roll(A, -1, 0)
        slo, shi = np.minimum(A, B), np.maximum(A, B)
        out = []
        for i in np.where(~self.flat)[0]:
            T = self.P[i]
            m = np.where(np.all(shi >= T.min(0), 1) & np.all(slo <= T.max(0), 1))[0]
            if not len(m):
                continue
            d = B[m] - A[m]
            e1, e2 = T[1] - T[0], T[2] - T[0]
            pv = np.cross(d, e2)
            det = pv @ e1
            ok = np.abs(det) > 1e-12
            inv = np.where(ok, 1.0 / np.where(ok, det, 1.0), 0.0)
            s = A[m] - T[0]
            u = np.einsum("ij,ij->i", s, pv) * inv
            q = np.cross(s, e1)
            v = np.einsum("ij,ij->i", d, q) * inv
            t = (q @ e2) * inv
            hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t >= 0) & (t <= 1)
            out += [(int(i), int(j)) for j in m[hit]]
        return out


    def plane_mates(self, tris, cos_max=0.9):
        """`tris` and the steep triangles of the same kind joined to them edge to edge, each facing within acos(cos_max)
        of the one it grows from (a wall's other half and its bent end pieces; a side wall at right angles is not)."""
        edges = collections.defaultdict(list)
        for i in np.where(~self.flat)[0]:
            v = [tuple(np.round(p, 3)) for p in self.P[i]]
            for a, b in ((0, 1), (1, 2), (2, 0)):
                edges[frozenset((v[a], v[b]))].append(int(i))
        out = set(tris)
        for seed in sorted(tris):
            todo = [seed]
            while todo:
                i = todo.pop()
                v = [tuple(np.round(p, 3)) for p in self.P[i]]
                for a, b in ((0, 1), (1, 2), (2, 0)):
                    for j in edges.get(frozenset((v[a], v[b])), ()):
                        if j not in out and self.K[j] == self.K[seed] and abs(float(self.N[j] @ self.N[seed])) > cos_max:
                            out.add(j)
                            todo.append(j)
        return out


def line_probes(pts, lat, chi):
    """The polylines (x, height, z) that test a closed line (pts (n, 3) AI x, y, height; lateral vectors; left / right
    wall chi) for walls across it: the line LINE_PROBES m up, moved across by PROBE_ACROSS of the way to its walls."""
    pts, lat, chi = (np.asarray(a, float) for a in (pts, lat, chi))
    out = []
    for f in PROBE_ACROSS:
        off = lat * (chi[:, 0] * f if f >= 0 else chi[:, 1] * -f)[:, None]
        for h in LINE_PROBES:
            out.append(np.c_[pts[:, 0] + off[:, 0], pts[:, 2] + h, pts[:, 1] + off[:, 1]])
    return out


def line_blocks(idx, pts, lat, chi):
    """{steep triangle: first segment of the closed line it blocks} (ColIndex.blocks over line_probes)."""
    out = {}
    for probe in line_probes(pts, lat, chi):
        for t, s in idx.blocks(probe):
            out[t] = min(s, out.get(t, s))
    return out


def _tri_rect(t, r):
    """Whether the 2-D triangle t ((x, z) x 3) overlaps the rectangle r (x0, z0, x1, z1) (separating axes)."""
    (ax, az), (bx, bz), (cx, cz) = t
    x0, z0, x1, z1 = r
    if max(ax, bx, cx) < x0 or min(ax, bx, cx) > x1 or max(az, bz, cz) < z0 or min(az, bz, cz) > z1:
        return False
    corners = ((x0, z0), (x1, z0), (x1, z1), (x0, z1))
    for (px, pz), (qx, qz) in (((ax, az), (bx, bz)), ((bx, bz), (cx, cz)), ((cx, cz), (ax, az))):
        nx, nz = qz - pz, px - qx
        pt = (ax * nx + az * nz, bx * nx + bz * nz, cx * nx + cz * nz)
        pc = [x * nx + z * nz for x, z in corners]
        if max(pt) < min(pc) or min(pt) > max(pc):
            return False
    return True


def _runs(mask):
    """The cyclic runs of True in `mask`: [[indices in order]] (one run of all of it when every value is True)."""
    n = len(mask)
    if mask.all():
        return [list(range(n))]
    s0 = int(np.argmin(mask))
    out, cur = [], []
    for k in range(1, n + 1):
        i = (s0 + k) % n
        if mask[i]:
            cur.append(i)
        elif cur:
            out.append(cur)
            cur = []
    return out + ([cur] if cur else [])


def line_floor(pts, lat, chi, void, idx):
    """The added collision of a closed line: [(kind, ((x, height, z) x 3), normal)]. Over every run of waypoints with no
    ground (`void`) and FLOOR_OVERLAP waypoints on past each end: a floor of kind ROAD_KIND from the line out to
    FLOOR_PAST m past its walls (the lateral vector `lat` times the wall chi `chi`, left / right), its vertices at the
    height of FM1's ground under them when that is within FLOOR_SNAP m of the line's (so it meets FM1's road without a
    step), else the line's; along the void waypoints a steep WALL_KIND wall at each edge, WALL_BELOW m under to
    WALL_ABOVE m over the line, facing it. Spans join several waypoints where the floor and walls stay within KNOT_DEV
    m of them (straights), at most KNOT_LEN m."""
    pts, lat, chi = (np.asarray(a, float) for a in (pts, lat, chi))
    n = len(pts)
    on = void.copy()
    for k in range(1, FLOOR_OVERLAP + 1):
        on |= np.roll(void, k) | np.roll(void, -k)
    width = np.linalg.norm(lat, axis=1)
    u = lat / np.maximum(width, 1e-9)[:, None]
    wl, wr = width * chi[:, 0], -width * chi[:, 1]

    def at(i, off):
        x, y = pts[i, 0] + u[i, 0] * off, pts[i, 1] + u[i, 1] * off
        g = idx.ground(x, y, pts[i, 2], FLOOR_SNAP)
        return np.array([x, pts[i, 2] if g is None else g[0], y])

    rings = {}

    def ring(i):
        # floor left edge, centre, floor right edge, left wall, right wall (x, height, z)
        if i not in rings:
            rings[i] = (at(i, wl[i] + FLOOR_PAST), at(i, 0.0), at(i, -wr[i] - FLOOR_PAST),
                        np.array([pts[i, 0] + u[i, 0] * wl[i], pts[i, 2], pts[i, 1] + u[i, 1] * wl[i]]),
                        np.array([pts[i, 0] - u[i, 0] * wr[i], pts[i, 2], pts[i, 1] - u[i, 1] * wr[i]]))
        return rings[i]

    def fits(run, a, b):
        # whether waypoints run[a + 1 .. b - 1] (all void) lie within KNOT_DEV of the spans run[a] -> run[b]
        if any(not void[run[k]] for k in range(a, b + 1)):
            return b == a + 1
        ra, rb = ring(run[a]), ring(run[b])
        if np.linalg.norm(rb[1] - ra[1]) > KNOT_LEN:
            return False
        for k in range(a + 1, b):
            r = ring(run[k])
            for j in (0, 1, 2, 3, 4):
                d = rb[j] - ra[j]
                t = float(np.clip((r[j] - ra[j]) @ d / max(float(d @ d), 1e-12), 0.0, 1.0))
                if np.linalg.norm(ra[j] + d * t - r[j]) > KNOT_DEV:
                    return False
        return True

    def tri(kind, a, b, c, toward):
        nrm = np.cross(b - a, c - a)
        if nrm @ toward < 0:
            b, c, nrm = c, b, -nrm
        nrm = nrm / max(float(np.linalg.norm(nrm)), 1e-12)
        return (kind, (tuple(map(float, a)), tuple(map(float, b)), tuple(map(float, c))), tuple(map(float, nrm)))

    out = []
    up = np.array([0.0, 1.0, 0.0])
    for run in _runs(on):
        knots, a = [0], 0
        while a < len(run) - 1:
            b = a + 1
            while b + 1 < len(run) and fits(run, a, b + 1):
                b += 1
            knots.append(b)
            a = b
        for ka, kb in zip(knots, knots[1:]):
            i, j = run[ka], run[kb]
            ra, rb = ring(i), ring(j)
            out += [tri(ROAD_KIND, ra[0], ra[1], rb[1], up), tri(ROAD_KIND, ra[0], rb[1], rb[0], up),
                    tri(ROAD_KIND, ra[1], ra[2], rb[2], up), tri(ROAD_KIND, ra[1], rb[2], rb[1], up)]
            if void[i] and void[j]:
                for w, side in ((3, -1.0), (4, 1.0)):
                    p, q = ra[w], rb[w]
                    inward = np.array([u[i, 0], 0.0, u[i, 1]]) * side
                    lo, hi = np.array([0.0, -WALL_BELOW, 0.0]), np.array([0.0, WALL_ABOVE, 0.0])
                    out += [tri(WALL_KIND, p + lo, q + lo, q + hi, inward), tri(WALL_KIND, p + lo, q + hi, p + hi, inward)]
    return out


def open_line_col(data, cells, line, rep):
    """(cells, grid): FM1's collision cells (fm1_col_cells) for a closed line `line` {pts (n, 3) AI x, y, height; lat
    (n, 2) lateral vectors; chi (n, 2) left / right wall chi}: the steep triangles across the line (line_blocks) and
    their other halves (ColIndex.plane_mates) taken out of every cell (FM1 closes its road with them past its finish
    and before its start), then line_floor's triangles added to every cell (and 10 m sub-cell) they overlap; the
    grid grown by whole cells where they reach past it, so FM1's cells keep their squares and contents; header bounds
    (cols, rows, x0, z0, x1, z1)."""
    L = lambda fmt, o: struct.unpack_from("<" + fmt, data, o)
    cols, rows = L("2I", 0)
    X0, Z0, X1, Z1 = L("4f", 8)
    cw, chh, mx, mz = L("4f", 0x34)
    pts = np.asarray(line["pts"], float)
    # the distinct triangles (a triangle sits in every cell it overlaps)
    key_of, keys = {}, []
    for c in cells:
        for kind, vs, nrm in c["T"]:
            k = (kind, tuple(c["V"][v] for v in vs))
            if k not in key_of:
                key_of[k] = len(keys)
                keys.append((k, nrm))
    idx = ColIndex([k[0] for k, _n in keys], [k[1] for k, _n in keys], [nrm for _k, nrm in keys])
    hits = line_blocks(idx, pts, line["lat"], line["chi"])
    gone = idx.plane_mates(hits)
    for t in sorted(gone):
        P = idx.P[t]
        log(rep, f"collision: kind {int(idx.K[t])} wall triangle across the line taken out"
                 + (f" (it blocks waypoint {hits[t]})" if t in hits else " (the other half of one)")
                 + f": x {P[:, 0].min():.0f} .. {P[:, 0].max():.0f}, AI y {P[:, 2].min():.0f} .. {P[:, 2].max():.0f}, "
                 f"height {P[:, 1].min():.1f} .. {P[:, 1].max():.1f} m")
    if gone:
        for c in cells:
            keep = [t for t, (kind, vs, _n) in enumerate(c["T"]) if key_of[(kind, tuple(c["V"][v] for v in vs))] not in gone]
            if len(keep) == len(c["T"]):
                continue
            tnew = {t: k for k, t in enumerate(keep)}
            used = sorted({v for t in keep for v in c["T"][t][1]})
            vnew = {v: k for k, v in enumerate(used)}
            c["T"] = [(c["T"][t][0], [vnew[v] for v in c["T"][t][1]], c["T"][t][2]) for t in keep]
            c["V"] = [c["V"][v] for v in used]
            c["subs"] = [None if s is None else [tnew[t] for t in s if t in tnew] for s in c["subs"]]
        keep = [i for i in range(len(keys)) if i not in gone]
        idx = ColIndex(idx.K[keep], idx.P[keep], idx.N[keep])
    void = np.array([idx.ground(x, y, h, GROUND_TOL) is None for x, y, h in pts])
    new = line_floor(pts, line["lat"], line["chi"], void, idx)
    # the grid grown by whole cells
    xs = [p[0] for _k, t, _n in new for p in t] or [X0]
    zs = [p[2] for _k, t, _n in new for p in t] or [Z0]
    kx = max(0, math.ceil((X0 - min(xs)) / cw))
    kz = max(0, math.ceil((Z0 - min(zs)) / chh))
    nx0, nz0 = X0 - kx * cw, Z0 - kz * chh
    nx1, nz1 = max(X1, max(xs)), max(Z1, max(zs))
    ncols, nrows = max(cols + kx, math.ceil((nx1 - nx0) / cw)), max(rows + kz, math.ceil((nz1 - nz0) / chh))
    by_grid = {}
    for c in cells:
        g = (c["grid"] // cols + kz) * ncols + c["grid"] % cols + kx
        c["grid"] = g
        by_grid[g] = c
    sub = cells[0]["rect"][4] if cells else 10.0
    dims = cells[0]["dims"] if cells else (12, 12)
    vmaps = {}
    added = 0
    for kind, t, nrm in new:
        t2 = [(p[0], p[2]) for p in t]
        gx0 = max(0, math.floor((min(p[0] for p in t2) - mx - nx0) / cw))
        gx1 = min(ncols - 1, math.floor((max(p[0] for p in t2) + mx - nx0) / cw))
        gz0 = max(0, math.floor((min(p[1] for p in t2) - mz - nz0) / chh))
        gz1 = min(nrows - 1, math.floor((max(p[1] for p in t2) + mz - nz0) / chh))
        for gz in range(gz0, gz1 + 1):
            for gx in range(gx0, gx1 + 1):
                g = gz * ncols + gx
                c = by_grid.get(g)
                rect = c["rect"][:4] if c else (nx0 + gx * cw - mx, nz0 + gz * chh - mz, nx0 + (gx + 1) * cw + mx,
                                                 nz0 + (gz + 1) * chh + mz)
                if not _tri_rect(t2, rect):
                    continue
                if c is None:
                    c = by_grid[g] = {"idx": 0, "grid": g, "dims": dims, "rect": (*rect, sub, sub, 1.0 / sub, 1.0 / sub),
                                      "V": [], "T": [], "subs": [None] * (dims[0] * dims[1])}
                vm = vmaps.setdefault(g, {})
                vs = []
                for p in t:
                    if p not in vm:
                        vm[p] = len(c["V"])
                        c["V"].append(p)
                    vs.append(vm[p])
                ti = len(c["T"])
                c["T"].append((kind, vs, nrm))
                added += 1
                rx0, rz0 = c["rect"][0], c["rect"][1]
                for b in range(max(0, math.floor((min(p[1] for p in t2) - rz0) / sub)),
                               min(dims[1] - 1, math.floor((max(p[1] for p in t2) - rz0) / sub)) + 1):
                    for a in range(max(0, math.floor((min(p[0] for p in t2) - rx0) / sub)),
                                   min(dims[0] - 1, math.floor((max(p[0] for p in t2) - rx0) / sub)) + 1):
                        if _tri_rect(t2, (rx0 + a * sub, rz0 + b * sub, rx0 + (a + 1) * sub, rz0 + (b + 1) * sub)):
                            s = b * dims[0] + a
                            c["subs"][s] = (c["subs"][s] or []) + [ti]
    out = [by_grid[g] for g in sorted(by_grid)]
    for k, c in enumerate(out):
        c["idx"] = k
    runs = _runs(void)
    step = float(np.mean(np.linalg.norm(np.diff(pts[:, :2], axis=0), axis=1)))
    nf = sum(1 for k, _t, _n in new if k == ROAD_KIND)
    log(rep, f"collision: the closed line ({len(pts)} waypoints) has no ground under {int(void.sum())} of them in "
             f"{len(runs)} stretch(es) " + ", ".join(f"wp {r[0]}-{r[-1]} ({len(r) * step:,.0f} m)" for r in runs)
             + f"; added {nf} floor triangles (kind {ROAD_KIND}) and {len(new) - nf} wall triangles (kind {WALL_KIND}), "
             f"{added} with the copies in every cell they overlap; grid {cols} x {rows} -> {ncols} x {nrows}, "
             f"cells {len(cells)} -> {len(out)}")
    return out, (ncols, nrows, nx0, nz0, nx1, nz1)


# -- cfg "edge_no_penalty": the road past the line's edge on FM4's no-penalty surfaces --------------------------------
# FM4's off-track test (sub_82351C68, read in the recompiled code) flags a car whose four wheels are all past the lateral
# vector's end (chi +-1) and each on a surface that Media\physics\surfaceTypes.xml marks IsPenaltySurface (a wheel in the
# air counts as one); the kerb arrays play no part. Asphalt, Asphault2 and Brick are penalty surfaces; FM4's own paved
# edges that may be driven use their twins (Fujimi Kaido: kind 20 under its line, 20 and 50 past its edges). FM1 has
# no such kinds, so wherever its road runs on past chi +-1 to a wall (wide yards) a car on the asphalt was "off track".
EDGE_TWINS = {0: 20, 5: 21, 10: 38}  # Asphalt, Asphault2, Brick -> their NoPenalty twins (only IsPenaltySurface and
#                                      the debug colour differ in surfaceTypes.xml)
EDGE_STEP = 0.25        # m: the road followed outwards from chi +-1 in steps of this, at every waypoint and half-way on
EDGE_RISE = 0.6         # m: each step's ground within this height of the last
EDGE_RAYS = (0.15, 0.5)  # m above the ground: a steep triangle between two steps at either height (a wall) ends the walk
EDGE_PAST_WALL = 2.0    # m: and no further past the line's wall chi than this (open ground beyond stays a penalty)
EDGE_REACH = 40.0       # m past chi +-1 at the most
_EDGE = {}


def _edge_init(K, P, N, pts, lat, walls):
    _EDGE.update(idx=ColIndex(K, P, N), pts=pts, lat=lat, walls=walls)


def _edge_walk(waypoints):
    """(triangles walked over within the bound, {(waypoint, side): m of open penalty ground walked past the bound})."""
    idx, pts, lat, walls = _EDGE["idx"], _EDGE["pts"], _EDGE["lat"], _EDGE["walls"]
    n = len(pts)
    marked, past = set(), {}
    for i in waypoints:
        for half in ((0.0, 0.5) if i + 1 < n else (0.0,)):
            p = pts[i] * (1.0 - half) + pts[min(i + 1, n - 1)] * half
            v = lat[i] * (1.0 - half) + lat[min(i + 1, n - 1)] * half
            nl = float(np.linalg.norm(v))
            if nl < 1e-6:
                continue
            for s, sgn in ((0, 1.0), (1, -1.0)):
                bound = (max(walls[i, s], 1.0) - 1.0) * nl + EDGE_PAST_WALL
                h, prev, d = p[2], None, 0.0
                while d <= EDGE_REACH:
                    x, z = p[:2] + v / nl * (nl + d) * sgn
                    g = idx.ground_at(x, z, h, EDGE_RISE)
                    if g is None or int(idx.K[g[1]]) not in EDGE_TWINS:
                        break
                    q = np.array([x, g[0], z])
                    if prev is not None and any(idx.crosses(prev + (0.0, r, 0.0), q + (0.0, r, 0.0)) for r in EDGE_RAYS):
                        break
                    if d <= bound:
                        marked.add(g[1])
                    else:
                        past[(i, s)] = max(past.get((i, s), 0.0), d - bound)
                    prev, h = q, g[0]
                    d += EDGE_STEP
    return marked, past


def edge_no_penalty(cells, edges, rep):
    """`cells` (fm1_col_cells' form) with the flat road triangles past the line's edge turned to their no-penalty twins
    (EDGE_TWINS). `edges` {pts (n, 3) AI x, y, height; lat (n, 2) lateral vectors; chi (n, 2) left / right wall chi}, the
    first n waypoints of the line (FM1's own). From chi +-1 outwards the walk follows flat ground of the EDGE_TWINS kinds
    to the first wall, no ground, a rise or EDGE_PAST_WALL past the wall chi; every triangle under it is turned. The
    waypoints in balanced chunks over the build's worker processes (the same triangles as one process)."""
    key_of, keys = {}, []
    for c in cells:
        for kind, vs, nrm in c["T"]:
            k = (kind, tuple(c["V"][v] for v in vs))
            if k not in key_of:
                key_of[k] = len(keys)
                keys.append((k, nrm))
    K, P, N = [k[0] for k, _n in keys], [k[1] for k, _n in keys], [nrm for _k, nrm in keys]
    pts = np.asarray(edges["pts"], float)
    lat = np.asarray(edges["lat"], float)
    walls = np.c_[np.asarray(edges["chi"], float)[:, 0], -np.asarray(edges["chi"], float)[:, 1]]
    n = int(edges["n"])
    jobs = max(1, int(_JOBS or os.cpu_count() or 1))
    chunks = [list(range(a, min(n, a + max(1, n // (4 * jobs) + 1)))) for a in range(0, n, max(1, n // (4 * jobs) + 1))]
    init = (K, P, N, pts[:n], lat[:n], walls[:n])
    if jobs > 1 and len(chunks) > 1:
        from concurrent.futures import ProcessPoolExecutor
        with ProcessPoolExecutor(min(jobs, len(chunks)), initializer=_edge_init, initargs=init) as ex:
            res = list(ex.map(_edge_walk, chunks))
    else:
        _edge_init(*init)
        res = [_edge_walk(ch) for ch in chunks]
    marked = set().union(*(m for m, _p in res))
    past = {}
    for _m, p in res:
        past.update(p)
    turned = Counter()
    for c in cells:
        T = []
        for kind, vs, nrm in c["T"]:
            if key_of[(kind, tuple(c["V"][v] for v in vs))] in marked:
                kind = EDGE_TWINS[kind]
            T.append((kind, vs, nrm))
        c["T"] = T
    for t in marked:
        turned[(int(K[t]), EDGE_TWINS[int(K[t])])] += 1
    left = [sorted(i for (i, s), m in past.items() if s == side and m >= 2.0) for side in (0, 1)]
    log(rep, f"collision: {len(marked)} road triangles past the line's edge (chi +-1, out to the walls) on no-penalty "
             f"surfaces, kinds " + ", ".join(f"{a} -> {b}: {c}" for (a, b), c in sorted(turned.items()))
             + f" (cfg edge_no_penalty); open ground 2 m or more past the walls' bound left a penalty beside "
             f"{len(left[0])} left and {len(left[1])} right waypoints")
    return cells


def line_radius(xy, k=5):
    """The radius (m) at every point of the closed polyline xy (n, 2): of the circle through the points k before, at
    and k after it (straight: inf)."""
    xy = np.asarray(xy, float)
    a, b, c = np.roll(xy, k, 0), xy, np.roll(xy, -k, 0)
    ab, bc, ca = (np.linalg.norm(q, axis=1) for q in (b - a, c - b, a - c))
    ar = np.abs((b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (b[:, 1] - a[:, 1]) * (c[:, 0] - a[:, 0])) / 2
    return np.where(ar > 1e-9, ab * bc * ca / (4 * np.maximum(ar, 1e-9)), np.inf)


def line_audit(col, geo, n_real):
    """A point-to-point route's closed AI line (`geo`, read_mlp; FM1's own waypoints first, n_real of them) against an
    FM4 .col: ground under each waypoint (a flat triangle within GROUND_TOL m of its height), the steep triangles across
    the line (line_blocks), the closing path's least radius (from 10 waypoints before its start to 10
    past the seam), and the stretches of FM1's line on ground of a kind other than ROAD_KIND. {ground (share), voids
    [(first, last, m)], blocks [(triangle, segment)], radius, radius_wp, kinds [(first, last, kind)], problems, text}."""
    pts = np.c_[geo["fWaypointX"], geo["fWaypointY"], geo["fWaypointZ"]]
    n = len(pts)
    idx = ColIndex.of_col(col)
    under = [idx.ground(x, y, h, GROUND_TOL) for x, y, h in pts]
    void = np.array([g is None for g in under])
    step = float(np.mean(np.linalg.norm(np.diff(pts[:, :2], axis=0), axis=1)))
    voids = [(r[0], r[-1], len(r) * step) for r in _runs(void)]
    blocks = sorted(line_blocks(idx, pts, np.c_[geo["fNormalX"], geo["fNormalY"]],
                                np.c_[geo["fLeftWallChi"], geo["fRightWallChi"]]).items(), key=lambda b: b[1])
    R = line_radius(pts[:, :2])
    sel = list(range(max(0, n_real - 10), n)) + list(range(0, 10))
    i_min = min(sel, key=lambda i: R[i])
    # (the road's no-penalty twin, cfg edge_no_penalty, counts as the road)
    other = np.array([g is not None and g[1] not in (ROAD_KIND, EDGE_TWINS[ROAD_KIND]) for g in under])
    other[n_real:] = False
    kinds = [(r[0], r[-1], Counter(under[i][1] for i in r).most_common(1)[0][0]) for r in _runs(other)]
    problems = len(voids) + len(blocks) + int(R[i_min] < CLOSE_RADIUS_MIN)
    text = (f"ground under {100.0 * (1.0 - void.mean()):.1f} % of the {n} waypoints"
            + (" (none under " + ", ".join(f"wp {a}-{b}, {m:,.0f} m" for a, b, m in voids) + ")" if voids else "")
            + f"; {len(blocks)} steep triangle crossing(s) of the line"
            + (" (at wp " + ", ".join(str(s) for _t, s in blocks[:8]) + ")" if blocks else "")
            + f"; the closing path's least radius {R[i_min]:.1f} m at wp {i_min} (needs {CLOSE_RADIUS_MIN:g})"
            + (f"; FM1's line on another kind than {ROAD_KIND} / {EDGE_TWINS[ROAD_KIND]}: "
               + ", ".join(f"wp {a}-{b} kind {k}" for a, b, k in kinds) if kinds else
               f"; FM1's line on kind {ROAD_KIND} / {EDGE_TWINS[ROAD_KIND]} throughout")
            + f"; problems {problems}")
    return {"ground": 1.0 - float(void.mean()), "voids": voids, "blocks": blocks, "radius": float(R[i_min]),
            "radius_wp": i_min, "kinds": kinds, "problems": problems, "text": text}


def read_col4(data):
    """[(kind, (p0, p1, p2) as (x, height, z), normal)] of an FM4 .col. The triangles' vertex offsets count from
    the cell's start, as FM1's do [V: the smallest offset on Tsukuba's, Suzuka's and Tokyo's files is 64, the
    vertex block's start; none points past the last vertex] (fm4track.read_col adds the vertex block's offset)."""
    n = struct.unpack_from(">I", data, 0x4C)[0]
    out = []
    for k in range(n):
        off = struct.unpack_from(">I", data, 0x54 + 24 * k)[0]
        nv, nt, vo, to = struct.unpack_from(">4I", data, off)
        for t in range(nt):
            q = off + to + 32 * t
            kind, _u, a, b, c = struct.unpack_from(">HH3I", data, q)
            out.append((kind, tuple(struct.unpack_from(">3f", data, off + o) for o in (a, b, c)),
                        struct.unpack_from(">3f", data, q + 16)))
    return out


# -- AI files ----------------------------------------------------------------------------------------------------
MLP_FMT = {"float": "f", "int32": "i", "int": "i", "uint32": "I", "int8": "b", "uint8": "B", "int16": "h", "uint16": "H"}


def write_mlp(fields):
    """An MLP file (FM4: big-endian arrays) of [(name, type, count, width, values or text)]: the text header with
    each array's offset, then the arrays in order."""
    def header(offs):
        lines = ["MLPDataStart:"] + [f"{n}:{t}:{c}:{w}:{o}" for (n, t, c, w, _v), o in zip(fields, offs)]
        return ("\n".join(lines) + "\nMLPDataEnd:\n").encode("latin-1")
    sizes = []
    for n, t, c, w, v in fields:
        sizes.append(c * w * (1 if t == "char" else struct.calcsize(MLP_FMT[t])))
    offs = [0] * len(fields)
    for _ in range(4):                       # the header's length depends on the offsets' digits
        h = header(offs)
        o = len(h)
        new = []
        for s in sizes:
            new.append(o)
            o += s
        if new == offs:
            break
        offs = new
    out = bytearray(header(offs))
    for (n, t, c, w, v), s in zip(fields, sizes):
        if t == "char":
            b = v.encode("latin-1")[:c * w]
            out += b + bytes(c * w - len(b))
        else:
            out += struct.pack(f">{c * w}{MLP_FMT[t]}", *v)
    return bytes(out)


def fm1_mlp_fields(data):
    """[(name, type, count, width, values)] of an FM1 MLP file (little-endian arrays)."""
    end = data.find(b"MLPDataEnd:\n")
    out = []
    for line in data[:end].decode("latin-1").split("\n")[1:]:
        if not line.strip():
            continue
        name, typ, n, m, off = line.split(":")
        n, m, off = int(n), int(m), int(off)
        if typ == "char":
            out.append((name, typ, n, m, data[off:off + n * m].split(b"\0")[0].decode("latin-1")))
        else:
            out.append((name, typ, n, m, list(struct.unpack_from(f"<{n * m}{MLP_FMT[typ]}", data, off))))
    return out


# -- a point-to-point route (cfg "open_line") -------------------------------------------------------------------
# FM4's own point-to-point races are stages: Tracks rows of RibbonConfiguration 2 whose StartLine / FinishLine are
# fractions of a closed base lap (Fujimi Kaido's and the Nordschleife's 16 rows; their .geo is the base's whole closed
# line, their splits, turn sections and camera cuts base-lap fractions). An FM1 route whose line is open is closed here
# the same way: a generated path from its last point round the outside of the track back to its first, which nobody
# drives (the stage ends at the finish line); a hidden base lap (Active 0) and one stage on it (FM1 track-port notes 2.4)
CLOSE_CLEAR = 40.0          # m: the generated path stays at least this far from the real line, away from its two ends
CLOSE_LOOK = 40             # m: how far ahead on the loop round the track the closing path steers (_steer_onto)
CLOSE_BLEND = 60            # m: the steered path's last offset from the loop fades out over this
CLOSE_RADIUS_MIN = 50.0     # m: the least radius `check` allows on the closing path and where it meets the line


def _hull(xy):
    """Convex hull of (n, 2) points, counter-clockwise (monotone chain)."""
    pts = sorted(set(map(tuple, np.asarray(xy, float).tolist())))

    def half(seq):
        h = []
        for p in seq:
            while len(h) >= 2 and (h[-1][0] - h[-2][0]) * (p[1] - h[-2][1]) - (h[-1][1] - h[-2][1]) * (p[0] - h[-2][0]) <= 0:
                h.pop()
            h.append(p)
        return h
    lower, upper = half(pts), half(reversed(pts))
    return np.array(lower[:-1] + upper[:-1])


def _outer_loop(xy, margin):
    """A closed (m, 2) polyline, points 1 m apart, round the convex hull of xy grown by `margin`, corners rounded
    (Chaikin, 5 rounds)."""
    unit = lambda v: v / max(float(np.linalg.norm(v)), 1e-9)
    H = _hull(xy)
    m = len(H)
    en = np.array([unit(np.array([H[(i + 1) % m][1] - H[i][1], H[i][0] - H[(i + 1) % m][0]])) for i in range(m)])
    r = []
    for i in range(m):
        nv = unit(en[i - 1] + en[i])
        r.append(H[i] + nv * margin / max(float(nv @ en[i]), 0.3))
    r = np.array(r)
    for _ in range(5):
        q, w = 0.75 * r + 0.25 * np.roll(r, -1, 0), 0.25 * r + 0.75 * np.roll(r, -1, 0)
        r = np.column_stack([q, w]).reshape(-1, 2)
    c = np.vstack([r, r[:1]])
    s = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(c, axis=0), axis=1))]
    t = np.arange(0.0, s[-1], 1.0)
    return np.c_[np.interp(t, s, c[:, 0]), np.interp(t, s, c[:, 1])]


def _steer_onto(p, h, O, radius):
    """(points 1 m apart from p, index of O where they end): from p heading h, onto the closed polyline O (1 m apart,
    followed in its own order) by pure pursuit of the point CLOSE_LOOK m ahead on it, turning no tighter than `radius`;
    once within 5 cm of it and parallel, the last offset fades out over CLOSE_BLEND m (smoothstep)."""
    n = len(O)
    unit = lambda v: v / max(float(np.linalg.norm(v)), 1e-12)
    p, h = np.asarray(p, float), unit(np.asarray(h, float))
    pts = [p.copy()]
    j = int(np.linalg.norm(O - p, axis=1).argmin())
    for _ in range(4 * n):
        w = (j + np.arange(-20, 200)) % n
        j = int(w[np.linalg.norm(O[w] - p, axis=1).argmin()])
        v = O[(j + CLOSE_LOOK) % n] - p
        al = math.atan2(h[0] * v[1] - h[1] * v[0], h @ v)
        th = max(-1.0 / radius, min(1.0 / radius, 2.0 * math.sin(al) / max(float(np.linalg.norm(v)), 1e-9)))
        rot = lambda a: np.array([math.cos(a) * h[0] - math.sin(a) * h[1], math.sin(a) * h[0] + math.cos(a) * h[1]])
        p = p + rot(th / 2)
        h = unit(rot(th))
        pts.append(p.copy())
        tj = unit(O[(j + 1) % n] - O[j])
        e = p - O[j]
        if abs(tj[0] * e[1] - tj[1] * e[0]) < 0.05 and abs(math.atan2(h[0] * tj[1] - h[1] * tj[0], h @ tj)) < 0.02:
            k = np.arange(1, CLOSE_BLEND + 1) / CLOSE_BLEND
            tail = O[(j + np.arange(1, CLOSE_BLEND + 1)) % n] + e * (1.0 - (3.0 * k ** 2 - 2.0 * k ** 3))[:, None]
            return np.vstack([np.array(pts), tail]), (j + CLOSE_BLEND) % n
    raise SystemExit("open_line: the closing path never reaches the loop round the track")


def _corner_route(xy, margin):
    """The closing path's first form (cfg "open_line" without "min_radius"): from the line's last point straight on for
    `margin` m, round the outside of its convex hull grown by `margin` (the shorter way), to `margin` m behind its first
    point and on to it; corners rounded (Chaikin), the two ends kept. A tight hook (about 5 m) at each end, where the
    straight run meets the hull's nearest corner."""
    unit = lambda v: v / max(float(np.linalg.norm(v)), 1e-9)
    a = xy[-1] + unit(xy[-1] - xy[-2]) * margin
    b = xy[0] - unit(xy[1] - xy[0]) * margin
    H = _hull(xy)
    m = len(H)
    en = np.array([unit(np.array([H[(i + 1) % m][1] - H[i][1], H[i][0] - H[(i + 1) % m][0]])) for i in range(m)])
    grown = []
    for i in range(m):
        nv = unit(en[i - 1] + en[i])
        grown.append(H[i] + nv * margin / max(float(nv @ en[i]), 0.3))
    grown = np.array(grown)
    ia = int(np.linalg.norm(grown - a, axis=1).argmin())
    ib = int(np.linalg.norm(grown - b, axis=1).argmin())
    walks = []
    for d in (1, -1):
        w, i = [ia], ia
        while i != ib:
            i = (i + d) % m
            w.append(i)
        walks.append(grown[w])
    length = lambda r: float(np.linalg.norm(np.diff(r, axis=0), axis=1).sum())
    route = min((np.vstack([xy[-1], a, w, b, xy[0]]) for w in walks), key=length)
    for _ in range(5):
        q = 0.75 * route[:-1] + 0.25 * route[1:]
        r = 0.25 * route[:-1] + 0.75 * route[1:]
        route = np.vstack([route[:1], np.column_stack([q, r]).reshape(-1, 2), route[-1:]])
    return route


def closing_path(P, margin, radius=None):
    """(m, 3) points (x, AI y, height) closing the open line P (n, 3): from its last point, in its heading, steered onto
    a loop round the outside of the line's convex hull grown by `margin` m (_outer_loop), round it the shorter way, and
    off it onto the line's first point in its heading (the same steering, backwards), never turning tighter than
    `radius` m; spaced as the line's own points, P's two ends not repeated, the height linear between them. Stops when
    the path comes within CLOSE_CLEAR m of the line away from its ends. With no `radius`, the first form
    (_corner_route: straight on for `margin` m, then to the hull's nearest corner, a 5 m hairpin at each end), for a
    route whose cars never reach the closing path (the run-off ends at a wall)."""
    P = np.asarray(P, float)
    xy = P[:, :2]
    step = float(np.mean(np.linalg.norm(np.diff(xy, axis=0), axis=1)))
    if radius is None:
        route = _corner_route(xy, margin)
    else:
        loop = _outer_loop(xy, margin)
        length = lambda r: float(np.linalg.norm(np.diff(r, axis=0), axis=1).sum())
        routes = []
        for O in (loop, loop[::-1].copy()):
            n = len(O)
            fwd, jf = _steer_onto(xy[-1], xy[-1] - xy[-3], O, radius)
            back, jr = _steer_onto(xy[0], xy[0] - xy[2], O[::-1].copy(), radius)
            jb = n - 1 - jr
            mid = O[(jf + 1 + np.arange((jb - jf - 1) % n)) % n]
            routes.append(np.vstack([fwd, mid, back[::-1]]))
        route = min(routes, key=length)
    s = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(route, axis=0), axis=1))]
    k = max(1, int(round(s[-1] / step)) - 1)
    t = s[-1] * np.arange(1, k + 1) / (k + 1)
    gen = np.c_[np.interp(t, s, route[:, 0]), np.interp(t, s, route[:, 1]), P[-1, 2] + (P[0, 2] - P[-1, 2]) * t / s[-1]]
    away = (t > 1.5 * margin) & (t < s[-1] - 1.5 * margin)
    clear = min((float(np.linalg.norm(xy - g[:2], axis=1).min()) for g in gen[away]), default=1e9)
    if clear < CLOSE_CLEAR:
        raise SystemExit(f"open_line: the generated path passes {clear:.0f} m from the line (needs {CLOSE_CLEAR:g}); "
                         f"raise the margin")
    return gen, clear


def extend_geo(fields, gen):
    """FM1's .geo fields with the generated points `gen` appended: lateral vectors of the line's median length on the
    side FM1 stores them, walls and kerbs at the edges (chi 1 / -1), the optimal line in the middle."""
    v = {f[0]: f for f in fields}
    n = len(v["fWaypointX"][4])
    P = np.c_[v["fWaypointX"][4], v["fWaypointY"][4]]
    N = np.c_[v["fNormalX"][4], v["fNormalY"][4]]
    allp = np.vstack([P, gen[:, :2]])
    tt = np.roll(allp, -1, 0) - np.roll(allp, 1, 0)
    tt /= np.maximum(np.linalg.norm(tt, axis=1, keepdims=True), 1e-9)
    side = 1.0 if np.median(tt[:n, 0] * N[:, 1] - tt[:n, 1] * N[:, 0]) >= 0 else -1.0
    lat = np.c_[-tt[n:, 1], tt[n:, 0]] * side * float(np.median(np.linalg.norm(N, axis=1)))
    add = {"fWaypointX": gen[:, 0], "fWaypointY": gen[:, 1], "fWaypointZ": gen[:, 2], "fNormalX": lat[:, 0],
           "fNormalY": lat[:, 1], "fNormalZ": np.zeros(len(gen)), "fLeftWallChi": np.ones(len(gen)),
           "fRightWallChi": -np.ones(len(gen)), "fChiOptimal": np.zeros(len(gen)), "fLeftCurbChi": np.ones(len(gen)),
           "fRightCurbChi": -np.ones(len(gen))}
    out = []
    for name, t, c, w, vals in fields:
        if name == "iLength":
            vals, c = [n + len(gen)], 1
        elif name in add:
            vals, c = list(vals) + [float(x) for x in add[name]], n + len(gen)
        elif c == n:
            raise SystemExit(f"open_line: .geo field {name} has a value per waypoint and no rule for the generated ones")
        out.append((name, t, c, w, vals))
    return out


def extend_seg(fields, n_real, n_all):
    """FM1's .seg fields with one straight segment from the line's last point over the generated ones to its first
    (as a closed line's last segment wraps: Tokyo's ends at waypoint 85, where its first starts)."""
    v = {f[0]: f[4] for f in fields}
    first = v["iStart"][0]
    add = {"iStart": n_real - 1, "iEnd": first, "iLength": n_all - (n_real - 1) + first + 1,
           "iApex": (n_real - 1 + (n_all - n_real + 1 + first) // 2) % n_all, "fPeakCurvature": 0.0, "iTurnType": 0}
    out = []
    for name, t, c, w, vals in fields:
        if name == "iNumSegments":
            vals = [vals[0] + 1]
        elif name == "iTrackLength":
            vals = [n_all]
        elif name in add:
            vals, c = list(vals) + [add[name]], c + 1
        out.append((name, t, c, w, vals))
    return out


def extend_lines(fields, seg_len):
    """A driving-line file (.irt, Level1-3: per segment and line, k offsets into the segment and 2k floats) with one
    more segment of `seg_len` waypoints in every line: its two ends, the floats 0 (FM1's own neutral record)."""
    out = []
    for name, t, c, w, vals in fields:
        if name == "m_iLastWrittenSegment":
            vals = [vals[0] + 1]
        elif name.startswith("line_int_"):
            vals, c = list(vals) + [2, 0, seg_len - 1], c + 3
        elif name.startswith("line_float_"):
            vals, c = list(vals) + [0.0] * 4, c + 4
        out.append((name, t, c, w, vals))
    return out


# cfg "kerbs_to_road": the kerbs (FM4's track edge) out to where the drivable road ends, short of the wall
KERB_ROAD_KINDS = (0, 5, 10)   # collision kinds of drivable road: asphalt, the thin strips across it, brick
KERB_STEP = 0.25               # m: the road followed outwards from the kerb in steps of this
KERB_MIN = 0.5                 # m: road past the kerb by less than this leaves the kerb as it is


def road_kerbs(geo_f, col_fm1, n, rep):
    """FM1's .geo fields with the kerbs (fLeftCurbChi / fRightCurbChi, FM4's track edges) of the first `n` waypoints
    moved out to where the drivable road ends, never past the wall. FM1 puts its kerbs at the lateral vector's end (chi
    1) on every waypoint, also where the road runs on to a wall further out (a wide yard: the player was "dinged for out
    of bounds" on its asphalt by the barriers, F10 12192); FM4's own lines keep their kerbs at the paved edge with the
    walls beyond the run-off. The road is followed outwards from the kerb in KERB_STEP steps over flat collision of the
    KERB_ROAD_KINDS (each step within 0.6 m of the last height) up to the wall chi."""
    v = {f[0]: f[4] for f in geo_f}
    P = np.c_[v["fWaypointX"], v["fWaypointY"], v["fWaypointZ"]]
    N = np.c_[v["fNormalX"], v["fNormalY"]]
    idx = ColIndex.of_col(write_col4(col_fm1, fm1_col_cells(col_fm1))[0])
    new = {"fLeftCurbChi": list(v["fLeftCurbChi"]), "fRightCurbChi": list(v["fRightCurbChi"])}
    moved = Counter()
    for name, wall, sgn in (("fLeftCurbChi", "fLeftWallChi", 1.0), ("fRightCurbChi", "fRightWallChi", -1.0)):
        for i in range(n):
            w, k0 = sgn * v[wall][i], sgn * v[name][i]
            nl = float(np.linalg.norm(N[i]))
            if nl < 1e-6 or w <= k0 + KERB_MIN / nl:
                continue
            h, c, last = P[i, 2], k0, k0
            while c <= w + 1e-9:
                x, z = P[i, :2] + N[i] * c * sgn
                gr = idx.ground(x, z, h, 0.6)
                if gr is None or gr[1] not in KERB_ROAD_KINDS:
                    break
                h, last = gr[0], c
                c += KERB_STEP / nl
            if last > k0 + KERB_MIN / nl:
                new[name][i] = sgn * last
                moved[name] += 1
    out = [(f, t, c, w, new[f] if f in new else vals) for f, t, c, w, vals in geo_f]
    log(rep, f"AI: kerbs moved out to the road's end before the wall on {moved['fLeftCurbChi']} left and "
             f"{moved['fRightCurbChi']} right waypoints (cfg kerbs_to_road)")
    return out


def convert_ai(cfg, src, rep):
    """{relative path under Media\\AI\\Tracks: bytes}: FM1's AI files as FM4's (the same schemas, big-endian; the
    driver lines' trackName this layout's; FM1's segment profiles have 6 columns, FM4's 8: FM1's last two
    repeated)."""
    ai = f"{cfg['env']}_00"
    a1 = cfg["fm1_ai"]
    out = OrderedDict()
    m = src.mega_file
    geo_f = fm1_mlp_fields(m(f"ai\\drivatarv2\\{a1}geometry.bin"))
    test = [t for t in os.environ.get("FM1ENV_TEST", "").split(",") if t]
    wmin = next((float(t[5:]) for t in test if t.startswith("wall=")), None)
    if wmin is not None:            # (test) walls no nearer than this chi
        geo_f = [(n, t, c, w, [max(x, wmin) for x in v] if n == "fLeftWallChi" else
                  [min(x, -wmin) for x in v] if n == "fRightWallChi" else v) for n, t, c, w, v in geo_f]
    if cfg.get("kerbs_to_road"):
        geo_f = road_kerbs(geo_f, src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.col"),
                           len({f[0]: f[4] for f in geo_f}["fWaypointX"]), rep)
    seg_f = fm1_mlp_fields(m(f"ai\\drivatarv2\\{a1}segmentation.bin"))
    ext = (lambda f: f)
    line = None
    if cfg.get("open_line"):
        # a point-to-point route: the line closed by a generated path, every per-segment file one segment longer
        gv = {f[0]: f[4] for f in geo_f}
        P = np.c_[gv["fWaypointX"], gv["fWaypointY"], gv["fWaypointZ"]]
        gen, clear = closing_path(P, cfg["open_line"]["margin"], cfg["open_line"].get("min_radius"))
        n_real, n_all = len(P), len(P) + len(gen)
        geo_f = extend_geo(geo_f, gen)
        seg_f = extend_seg(seg_f, n_real, n_all)
        seg_len = n_all - (n_real - 1) + seg_f[[f[0] for f in seg_f].index("iStart")][4][0] + 1
        ext = lambda f: extend_lines(f, seg_len)
        line = {"n_real": n_real, "n_all": n_all}
        log(rep, f"AI: the open line ({n_real} waypoints) closed by {len(gen)} generated ones, "
                 f"{float(np.linalg.norm(np.diff(gen[:, :2], axis=0), axis=1).sum()):,.0f} m round the outside of the track "
                 f"(at least {clear:.0f} m from the line away from its ends); .seg, .irt, Level1-3 and the segment profile "
                 f"one straight segment longer")
    out[f"{ai}.geo"] = write_mlp(geo_f)
    out[f"{ai}.seg"] = write_mlp(seg_f)

    def named(fields, name=ai):
        # trackName is one string of the layout name's length (FM4: "trackName:char:1:9" = suzuka_00); the first
        # builds wrote 8 x 5 chars (FM1's width kept), and the game drove neither the AI nor the line colours by them
        return [(n, t, 1, len(name), name) if n == "trackName" else (n, t, c, w, v) for n, t, c, w, v in fields]
    lines_f = {f"{{}}.irt": ext(fm1_mlp_fields(m(f"ai\\drivatarv2\\interaction-rt-{a1}.bin")))}
    for lvl in (1, 2, 3):
        lines_f[f"Level{lvl}/{{}}.bin"] = ext(fm1_mlp_fields(m(f"ai\\drivatarv2\\level{lvl}\\{a1}.bin")))
    for rel, f in lines_f.items():
        out[rel.format(ai)] = write_mlp(named(f))
    sp = fm1_mlp_fields(m(f"ai\\drivatarv2\\segmentprofiles\\{a1}\\default.bin"))
    if line is not None:
        # the generated segment's profile row: 1.0 (a neutral target speed)
        sp = [(n, t, c + 1, w, list(v) + [1.0] * w) if n == "matfSegmentData" else (n, t, c, w, v) for n, t, c, w, v in sp]
    fixed = []
    for n, t, c, w, v in sp:
        if n == "matfSegmentData" and w == 6:
            rows_ = [v[i * 6:(i + 1) * 6] for i in range(c)]
            v = [x for r in rows_ for x in r + r[4:6]]
            w = 8
        if n == "matfSegmentData" and cfg.get("ai_profile_zero_neutral"):
            # FM4 multiplies each waypoint's target speed by the profile value its driver reads (sub_82A9F438 via
            # sub_8235D0A8): FM1 leaves a segment without an entry at 0, which in FM4
            # is a target speed of 0 - the AI crawling and the racing line red at any speed. FM1's 0 -> 1.0 (neutral);
            # its own scales (0.75, 0.95, 1.0) stay
            v = [1.0 if x == 0 else x for x in v]
        fixed.append((n, t, c, w, v))
    out[f"SegmentProfiles/{ai}/default.bin"] = write_mlp(fixed)
    if line is not None:
        # the stage's layout (ribbon 1): the base's files under its name, as Fujimi Kaido's stages carry the base's whole
        # line (FujimiKaido_01.geo = fujimikaido_00.geo)
        for r in sorted({x for lk in looks(cfg) for x in (lk["base"], lk["stage"]) if x}):
            st = f"{cfg['env']}_{r:02d}"
            for rel in (f"{ai}.geo", f"{ai}.seg", f"SegmentProfiles/{ai}/default.bin"):
                out[rel.replace(ai, st)] = out[rel]
            for rel, f in lines_f.items():
                out[rel.format(st)] = write_mlp(named(f, st))
    geo = read_mlp(out[f"{ai}.geo"])
    pts = list(zip(geo["fWaypointX"], geo["fWaypointY"]))
    L = sum(math.dist(pts[i - 1], pts[i]) for i in range(1, len(pts)))
    if cfg.get("pit"):
        out[f"{ai}.pit"] = pit_file(cfg, geo, rep)
    log(rep, f"AI: {ai}.geo ({len(pts)} waypoints, {L:,.0f} m), .seg, .irt, Level1-3, SegmentProfiles (6 -> 8 columns: "
             f"FM1's last two repeated) from FM1's drivatarv2 files, big-endian"
             + ("; .pit along FM1's pit lane" if cfg.get("pit") else "")
             + (f"; the stage's layout {cfg['env']}_01 the same line" if line else ""))
    return out, line


# -- cameras -----------------------------------------------------------------------------------------------------
def fm1_cams_to_fm3(text, cut=None):
    """FM1's <TrackSegCams> as FM3's <Cams> (what fm3track.convert_cams takes) [V: the FM1 / FM3 / FM4 files side by
    side]: FM1 writes true / false, CamRotType for RotAnimType, EaseInPos / EaseOutPos,
    PlaybackTime and keys without times (spread evenly over it here); positions are the same frame
    as FM4's camera files (y up, z = +AI y). The first cut, which FM1 starts just before the line
    (StartCut -0.0177), starts at 0. Camera shake off, as on FM4's own tracks (FM1 has it on 19 of
    Tokyo's 21 cuts; FM4's Suzuka, Catalunya, Hockenheim on none); FM1's auto-zoom stays."""
    import xml.etree.ElementTree as ET
    r1 = ET.fromstring(text)
    out = ET.Element("Cams", OrderedDict([("CutQueueType", "TrackSeg"), ("NumCams", "0")]))
    b = lambda v: "1" if str(v).lower() == "true" else "0"
    n = 0
    for c in r1:
        if c.tag != "Cam":
            continue
        an = c.find("Anim")
        if an is None:
            continue
        keys = [k for k in an.iter("Key")]
        start = max(0.0, float(c.get("StartCut", "0")))
        if cut is not None:
            # (a point-to-point route) FM1's cut times are fractions of its open line, FM4's of the closed base lap
            start = cut(start)
        cam = ET.SubElement(out, "Cam", OrderedDict([
            ("Group", "0"), ("Type", c.get("Type", "Animateable")), ("StartCut", f"{start:.6f}"),
            ("CameraManShakeOn", "0"), ("AutoZoomOn", b(c.get("AutoZoomOn"))),
            ("AutoZoomScale", "1.000000")]))
        play = float(an.get("PlaybackTime", "0"))
        a = ET.SubElement(cam, "Anim", OrderedDict([
            ("PosAnimType", an.get("PosAnimType", "WorldSpace")), ("RotAnimType", an.get("CamRotType", "WorldSpace")),
            ("ConstVelCamSpeed", an.get("ConstVelCamSpeed", "0.000000") if an.get("UseConstVel") == "true" else "0.000000"),
            ("EaseIn", f"{float(an.get('EaseInPos', '0')):.6f}"),
            ("EaseOut", f"{max(0.0, 1.0 - float(an.get('EaseOutPos', '1'))):.6f}"), ("NumKeys", str(len(keys)))]))
        for i, k in enumerate(keys):
            t = play * i / (len(keys) - 1) if len(keys) > 1 else 0.0
            ET.SubElement(a, "Key", OrderedDict([("Time", f"{t:.6f}")] + [(x, k.get(x, "0")) for x in
                                                 ("PosX", "PosY", "PosZ", "Yaw", "Pitch", "Roll", "FOV")]))
        pe = ET.SubElement(cam, "PostEffectsAnim", OrderedDict([("DOFMode", "Off"), ("MotionBlurAmount", "0.150000"),
                                                                  ("NumKeys", "1")]))
        ET.SubElement(pe, "Key", OrderedDict([("Time", "0.000000")] + [(x, "0.000000") for x in (
            "Saturation", "Exposure", "Brightness", "Contrast", "Sepia", "Blur", "VignetteAngle", "VignettePosX",
            "VignettePosY", "VignetteScaleX", "VignetteScaleY", "VignettePower", "VignetteColor.x", "VignetteColor.y",
            "VignetteColor.z", "VignetteColor.w")]))
        ET.SubElement(cam, "FadeInOptions", {"Duration": "0.000000"})
        ET.SubElement(cam, "FadeOutOptions", {"Duration": "0.000000"})
        ET.SubElement(cam, "CameraPhysics", {"NumLayers": "0"})
        n += 1
    out.set("NumCams", str(n))
    lines = [""]
    fm3track.xml_out(out, 0, "\r\n", lines)
    return "\r\n".join(lines) + "\r\n"


def finish_cam(seg3, fc, route, ai_pts, rep):
    """A point-to-point route's finish cut as FM4's own stages have it (cfg open_line "finish_cam")
    [V: the 16 stage layouts of Fujimi Kaido and the Nordschleife; 14 of them]: the cut held after the finish is a
    fixed camera - world-space position and world-space rotation, so it does not turn after the cars - set within 75 m
    of the line and aimed at it, and no cut follows it for the rest of the lap (or the next is kilometres on), so after
    the flag the view stays on the finish line while the cars drive on out of it. Here the cut running at the finish keeps its start and becomes
    one still key `past` m past the finish along the closed line, `side` m across it (+: towards (-heading y, heading
    x) of the AI frame), `up` m over the line, aimed at the line's middle `aim_up` m over the finish (FM4's camera
    frame: x, height, z = +AI y; yaw = atan2(dx, dz) in degrees, pitch + down), vertical field of view `fov`; every
    later cut is left out. `seg3`: FM3-form cuts (fm1_cams_to_fm3) in lap fractions."""
    import xml.etree.ElementTree as ET
    P = np.array(ai_pts, float)
    acc, lap = route["acc"], route["lap"]
    n = len(P)

    def at(s):
        s %= lap
        i = int(np.searchsorted(acc, s, side="right")) - 1
        t = (s - acc[i]) / max(acc[i + 1] - acc[i], 1e-9)
        a, b = P[i % n], P[(i + 1) % n]
        hd = (b[:2] - a[:2]) / max(float(np.linalg.norm(b[:2] - a[:2])), 1e-9)
        return a + (b - a) * t, hd
    f_pt, _ = at(route["finish_s"])
    c_pt, hd = at(route["finish_s"] + fc["past"])
    x = c_pt[0] - hd[1] * fc["side"]
    z = c_pt[1] + hd[0] * fc["side"]
    h = c_pt[2] + fc["up"]
    dx, dz, dh = f_pt[0] - x, f_pt[1] - z, (f_pt[2] + fc.get("aim_up", 0.5)) - h
    yaw = math.degrees(math.atan2(dx, dz))
    pitch = math.degrees(math.atan2(-dh, math.hypot(dx, dz)))
    r = ET.fromstring(seg3)
    cams = [c for c in r if c.tag == "Cam"]
    starts = [float(c.get("StartCut")) for c in cams]
    j = max(i for i, s in enumerate(starts) if s <= route["finish"])
    cam = cams[j]
    later = [c for c in cams[j + 1:]]
    for c in later:
        r.remove(c)
    cam.set("AutoZoomOn", "0")
    an = cam.find("Anim")
    for k in an.findall("Key"):
        an.remove(k)
    an.set("PosAnimType", "WorldSpace")
    an.set("RotAnimType", "WorldSpace")
    an.set("EaseIn", "0.000000")
    an.set("EaseOut", "0.000000")
    an.set("NumKeys", "1")
    ET.SubElement(an, "Key", OrderedDict([("Time", "0.000000"), ("PosX", f"{x:.6f}"), ("PosY", f"{h:.6f}"),
                                          ("PosZ", f"{z:.6f}"), ("Yaw", f"{yaw:.6f}"), ("Pitch", f"{pitch:.6f}"),
                                          ("Roll", "0.000000"), ("FOV", f"{fc['fov']:.6f}")]))
    r.set("NumCams", str(sum(1 for c in r if c.tag == "Cam")))
    lines = [""]
    fm3track.xml_out(r, 0, "\r\n", lines)
    log(rep, f"cameras: the finish cut (#{j}, from {starts[j]:.6f}, {(starts[j] - route['finish']) * lap:+.0f} m) fixed "
             f"{fc['past']:g} m past the finish, {fc['side']:g} m across, {fc['up']:g} m up, looking back at the line "
             f"(yaw {yaw:.1f}, pitch {pitch:.1f}, field of view {fc['fov']:g}) to the end of the lap; "
             f"{len(later)} later cut(s) left out")
    return "\r\n".join(lines) + "\r\n"


def prerace_cams(cfg, segcams3, donor_media, ai_pts, rep, borrowed, start_s=0.0):
    """Pre-race cuts in FM4's rhythm (fm3env.prerace's rule): the opening world-space cut, then the donor ribbon's car
    cuts with their car markers moved onto this line 30 m past the start. The opening cut is cfg['prerace_vista']'s
    keys on the donor's opening cut (its fades, depth of field and no camera shake), or else one wide cut of FM1's (FOV
    30 degrees or more, 3 m or more over the line, the nearest to the start), 8 s. cfg "prerace_car" {"at": m, "right":
    m}: the markers `at` m past the start line (negative: before it; default 30) and every one `right` m right of the
    line (FM4's MetersRightOfCenterLine sense; default each marker's own donor offset, clamped to 3 m)."""
    import xml.etree.ElementTree as ET
    env4, drib = cfg["donor"], cfg["donor_ribbon"]
    donor = ci(donor_media, f"Ribbon_{drib:02d}", "PreRaceCams.xml").read_text(encoding="latin-1")
    from fm4track import geo_points
    dpts = geo_points(ci(fm3track.FM4_MEDIA, "AI", "Tracks", f"{env4}_{drib:02d}.geo"))
    own = cfg.get("prerace_vista")
    pick = None
    if own:
        pick = next(c for c in ET.fromstring(donor) if c.tag == "Cam")
        an = pick.find("Anim")
        for k in an.findall("Key"):
            an.remove(k)
        an.set("NumKeys", str(len(own["keys"])))
        for t, x, y, z, yaw, pitch, fov in own["keys"]:
            ET.SubElement(an, "Key", OrderedDict(
                [("Time", f"{t:.6f}"), ("PosX", f"{x:.6f}"), ("PosY", f"{y:.6f}"), ("PosZ", f"{z:.6f}"), ("Yaw", f"{yaw:.6f}"),
                 ("Pitch", f"{pitch:.6f}"), ("Roll", "0.000000"), ("FOV", f"{fov:.6f}"), ("TimeC0", "0")]))
    else:
        r = ET.fromstring(segcams3)
        for i, c in enumerate(r):
            a = c.find("Anim")
            k = a.find("Key") if a is not None else None
            if a is None or k is None or a.get("PosAnimType") != "WorldSpace":
                continue
            x, y, z, fov = (float(k.get(q)) for q in ("PosX", "PosY", "PosZ", "FOV"))
            near = min(ai_pts, key=lambda p: (p[0] - x) ** 2 + (p[1] - z) ** 2)
            if fov >= 30.0 and y - near[2] >= 3.0:
                pick = c
                break
        if pick is None:
            pick = next(c for c in r if c.tag == "Cam")
    vista = ET.Element("Cams", {"CutQueueType": "Time"})
    pick.set("StartCut", "0.000000")
    vista.append(pick)
    end = ET.SubElement(vista, "Cam", {"StartCut": f"{own['seconds'] if own else 8.0:.6f}"})
    lines = [""]
    fm3track.xml_out(vista, 0, "\r\n", lines)
    out = fm3track.prerace_fm4_rhythm("\r\n".join(lines), donor, [0], rep)

    def frame(pts, k):
        p, q = pts[k], pts[(k + 2) % len(pts)]
        h = math.atan2(q[0] - p[0], q[1] - p[1])
        return p, h, (math.cos(h), -math.sin(h))
    acc = [0.0]
    for i in range(1, len(ai_pts)):
        acc.append(acc[-1] + math.dist(ai_pts[i - 1][:2], ai_pts[i][:2]))
    # (start_s: a stage's start line, m along the line)
    pc = cfg.get("prerace_car") or {}
    kn = min(range(len(ai_pts)), key=lambda i: abs(acc[i] - (start_s + pc.get("at", 30.0))))
    pn, hn, nn = frame(ai_pts, kn)

    def move(m):
        x, y, z, w, yaw = (float(m.group(i)) for i in range(1, 6))
        kd = min(range(len(dpts)), key=lambda i: (dpts[i][0] - x) ** 2 + (dpts[i][1] - z) ** 2)
        pd, hd, nd = frame(dpts, kd)
        side = max(-3.0, min(3.0, (x - pd[0]) * nd[0] + (z - pd[1]) * nd[1]))
        if "right" in pc:
            # (nn is the line's right: (cos h, -sin h), as db_rows' grid slots)
            side = float(pc["right"])
        return (f'CarPosition.x="{pn[0] + side * nn[0]:.6f}" CarPosition.y="{pn[2] + (y - pd[2]):.6f}" '
                f'CarPosition.z="{pn[1] + side * nn[1]:.6f}" CarPosition.w="{w:.6f}" CarYaw="{yaw - hd + hn:.6f}"')
    out = re.sub(r'CarPosition\.x="([^"]+)" CarPosition\.y="([^"]+)" CarPosition\.z="([^"]+)" '
                 r'CarPosition\.w="([^"]+)" CarYaw="([^"]+)"', move, out)
    borrowed.append(f"pre-race car cuts = FM4 {env4} ribbon {drib}'s PreRaceCams.xml (markers moved onto "
                    f"{'Tokyo' if cfg['env'] == 'Tokyo' else 'this track'}'s line)")
    if pc:
        log(rep, f"pre-race car: {pc.get('at', 30.0):g} m past the start line, "
                 + (f"{pc['right']:g} m right of the line" if "right" in pc else "the donor's offsets")
                 + f" (waypoint {kn}: {pn[0]:.2f}, {pn[1]:.2f})")
    return out


# -- environment files -------------------------------------------------------------------------------------------
def sun_vector(cfg):
    """Unit vector towards the sun (render frame) from cfg["sun"]'s elevation and azimuth."""
    e, a = math.radians(cfg["sun"]["elevation"]), math.radians(cfg["sun"]["azimuth"])
    return (math.cos(e) * math.cos(a), math.sin(e), math.cos(e) * math.sin(a))


# The donor's dome (Suzuka model 8, 279 vertices, shader sky_diff_1, one resident-only texture) maps v to
# the elevation (0 at the zenith, 0.98 at the horizon; correlation -0.98) and u to the azimuth, u = 0.689
# + azimuth / 360 (degrees, render frame; wrapping) [V, its vertices decoded; Suzuka's painted sun is at u
# 0.288 with its light at -141.8, and F10 18262's cube showed the glow placed by the other sign at +142]
DOME_U0 = 0.689
SKY_SIZE = (4096, 1024)

# A dark sky in DXT1 (cfg "sky" "dxt_dither"). The dome's pixel shader (sky_diff_1) draws texel x skyScale, nothing else
# (no fog, no vertex colour), and the texel is read through the PWL gamma, linear below 64 / 255: a night sky of texels
# 5-74 sits where DXT1's 5:6:5 endpoints are 8 / 4 levels apart, 15-130 % of the value. The default encoder (one block
# colour truncated to the grid) drew bands up to 8 levels high with hue shifts (green, blue) at the zenith; the tone map
# lifts them into visible steps. This encoder picks each block's endpoints among the 5:6:5 grid corners round its
# colours (the pair whose line passes nearest them, a short line preferred: the dither's own noise), and picks each
# texel's palette entry along that line with a 4 x 4 ordered dither: a block's average lands on the picture's colour,
# the step left is a fine pattern a third of a grid step high. Same format and size; skyScale (read by many other
# shaders) unchanged.
_BAYER4 = (np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float64) + 0.5) / 16
_L5 = np.array([(i << 3) | (i >> 2) for i in range(32)], np.float64)
_L6 = np.array([(i << 2) | (i >> 4) for i in range(64)], np.float64)


def _grid_brackets(x):
    """(n, 3, 2) 5:6:5 indices below / above each colour of (n, 3) float 0-255 (the same twice at the ends)."""
    out = np.empty(x.shape + (2,), np.int64)
    for c, lv in enumerate((_L5, _L6, _L5)):
        lo = np.clip(np.searchsorted(lv, x[:, c], side="right") - 1, 0, len(lv) - 1)
        out[:, c, 0] = lo
        out[:, c, 1] = np.minimum(lo + 1, len(lv) - 1)
    return out


def _dither_chunk(b, thr):
    """BC1 blocks of (n, 16, 3) float blocks (thr: (16,) dither thresholds): ((n, 8) uint8, (n, 3) the blocks' mean
    error, picture - palette colours drawn)."""
    n = len(b)
    mean = b.mean(1)
    cen = b - mean[:, None]
    cov = np.einsum("nki,nkj->nij", cen, cen)
    axis = np.ones((n, 3)) / math.sqrt(3)
    for _ in range(8):
        axis = np.einsum("nij,nj->ni", cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-9)
    t = np.einsum("nki,ni->nk", cen, axis)
    ends = [mean + axis * t.min(1, keepdims=True), mean + axis * t.max(1, keepdims=True)]
    corner = np.array([[(k >> c) & 1 for c in range(3)] for k in range(8)])            # (8, 3) floor / ceil
    cand = []                                                                           # [lo, hi]: (n, 8, 3) indices
    for e in ends:
        br = _grid_brackets(e)
        cand.append(np.stack([br[:, np.arange(3), corner[k]] for k in range(8)], 1))
    lv = (_L5, _L6, _L5)
    col = [np.stack([lv[c][x[..., c]] for c in range(3)], -1) for x in cand]           # (n, 8, 3) colours
    p1 = np.repeat(col[0], 8, 1)                                                        # (n, 64, 3) the lo end
    p0 = np.tile(col[1], (1, 8, 1))                                                     # the hi end
    d = p0 - p1
    dd = (d * d).sum(-1)                                                                # (n, 64)
    rel = b[:, None, :, :] - p1[:, :, None, :]                                          # (n, 64, 16, 3)
    tt = np.clip(np.einsum("npki,npi->npk", rel, d) / np.maximum(dd, 1e-9)[..., None], 0, 1)
    tt = np.where(dd[..., None] > 0, tt, 0.0)
    err = ((rel - tt[..., None] * d[:, :, None, :]) ** 2).sum((-1, -2)) + dd * (16 / 108)
    best = err.argmin(1)
    r = np.arange(n)
    i1 = np.repeat(cand[0], 8, 1)[r, best]                                              # (n, 3) indices
    i0 = np.tile(cand[1], (1, 8, 1))[r, best]
    pos = np.clip(np.floor(tt[r, best] * 3 + thr[None, :]), 0, 3).astype(np.int64)      # 0 = lo .. 3 = hi
    drawn = p1[r, best][:, None, :] + (pos / 3.0)[..., None] * d[r, best][:, None, :]
    c_lo =(i1[:, 0] << 11) | (i1[:, 1] << 5) | i1[:, 2]
    c_hi = (i0[:, 0] << 11) | (i0[:, 1] << 5) | i0[:, 2]
    swap = c_hi < c_lo
    c0, c1 = np.where(swap, c_lo, c_hi), np.where(swap, c_hi, c_lo)
    pos = np.where(swap[:, None], 3 - pos, pos)                                         # 3 = c0 .. 0 = c1
    idx = np.array([1, 3, 2, 0])[pos]                                                   # BC1: 0 c0, 1 c1, 2 2/3 c0, 3 1/3 c0
    idx = np.where((c0 == c1)[:, None], 0, idx)                                         # one colour: index 0 (c0) only
    bits = (idx.astype(np.uint32) << (2 * np.arange(16, dtype=np.uint32))).sum(1).astype(np.uint32)
    out = np.zeros((n, 8), np.uint8)
    out[:, 0], out[:, 1] = c0 & 0xFF, c0 >> 8
    out[:, 2], out[:, 3] = c1 & 0xFF, c1 >> 8
    for k in range(4):
        out[:, 4 + k] = (bits >> (8 * k)) & 0xFF
    return out, (b - drawn).mean(1)


def encode_dxt1_dither(img, jobs=None):
    """Linear DXT1 blocks (GPU byte order, as homespace_floor.encode_level 18) of an (h, w, >=3) float 0-255 picture,
    endpoints on the grid corners round each block's colours and the texels ordered-dithered along them (see above).
    Block rows top to bottom, each block's mean error (the line's hue offset, the dither's remainder) added to the block
    below it, so the next row makes up for it (the error left is a fine pattern, not a band). Strips of block columns are
    independent: over threads (build --jobs, else the CPU count); the bytes do not depend on it."""
    from concurrent.futures import ThreadPoolExecutor
    hf = _hf()
    h, w = img.shape[:2]
    ph, pw = hf.xds.align(h, 4), hf.xds.align(w, 4)
    a = np.asarray(img, np.float64)[..., :3]
    if (ph, pw) != (h, w):
        a = np.pad(a, ((0, ph - h), (0, pw - w), (0, 0)), mode="edge")
    hb, wb = ph // 4, pw // 4
    b = hf._blocks(a).reshape(hb, wb, 16, 3)
    thr = _BAYER4.reshape(16)
    width = 64
    strips = [(x, min(wb, x + width)) for x in range(0, wb, width)]

    def strip(s):
        x0, x1 = s
        out = np.empty((hb, x1 - x0, 8), np.uint8)
        carry = np.zeros((x1 - x0, 3))
        for y in range(hb):
            full = b[y, x0:x1] + carry[:, None, :]
            want = np.clip(full, 0, 255)
            out[y], err = _dither_chunk(want, thr)
            carry = (full - want).mean(1) + err
        return out

    n = max(1, int(jobs or _JOBS or os.cpu_count() or 1))
    with ThreadPoolExecutor(min(n, len(strips))) as ex:
        parts = list(ex.map(strip, strips))
    return np.concatenate(parts, 1).tobytes()


def dome_picture(donor, size):
    """(h, w, 3) float picture of the donor's Sunset dome (SKY_MODEL's texture, a CAFF single DXT5), resized."""
    from PIL import Image
    hf = _hf()
    data = donor.read(f"_0x{donor.pvs.slots[donor.pvs.models[SKY_MODEL][0][0]][0]:08x}.bin")
    i = data.find(b"texture\x00")
    fw = struct.unpack_from(">I", data, i + 0x18)[0]
    w, h = struct.unpack_from(">HH", data, i + 0x24)
    if fw & 0x3F != 20:
        raise SystemExit(f"the donor's dome: format word {fw:08X}, expected DXT5")
    gpu = data[len(data) - w * h:]
    lin = bytes(hf.xds.untile(hf.xds.endian_swap(gpu, (fw >> 6) & 3), (w + 3) // 4, (h + 3) // 4, (w + 3) // 4, 16))
    img = hf.decode_level(20, w, h, lin)[..., :3].astype(np.uint8)
    return np.asarray(Image.fromarray(img).resize(size, Image.LANCZOS), np.float64)


def dome_picture_any(env, model, size, wrap=False):
    """(h, w, 3) float picture of FM4 environment `env`'s dome model `model` (its ribbon 0 .pvs; a CAFF single texture,
    DXT1 or DXT5, Xenos-tiled in 32-block rows: FM4's domes are 8192 x 1024 to 8192 x 2048), resized; read from the
    player's FM4 at build time as the donor's dome is."""
    from PIL import Image
    hf = _hf()
    d = Donor(env, 0)
    data = d.read(f"_0x{d.pvs.slots[d.pvs.models[model][0][0]][0]:08x}.bin")
    i = data.find(b"texture\x00")
    fw = struct.unpack_from(">I", data, i + 0x18)[0]
    w, h = struct.unpack_from(">HH", data, i + 0x24)
    fmt = fw & 0x3F
    if fmt not in (18, 20):
        raise SystemExit(f"{env}'s dome {model}: format word {fw:08X}, not DXT1 / DXT5")
    bpb = 8 if fmt == 18 else 16
    wb, hb = (w + 3) // 4, (h + 3) // 4
    gpu = data[len(data) - hf.xds.align(wb, 32) * hf.xds.align(hb, 32) * bpb:]
    lin = bytes(hf.xds.untile(hf.xds.endian_swap(gpu, (fw >> 6) & 3), wb, hb, hf.xds.align(wb, 32), bpb))
    img = hf.decode_level(fmt, w, h, lin)[..., :3].astype(np.uint8)
    if wrap:
        return _wrap_resize(img.astype(np.float64), size, Image.LANCZOS)
    return np.asarray(Image.fromarray(img).resize(size, Image.LANCZOS), np.float64)


def _blur(a, sigma):
    """`a` (h, w[, c]) blurred by a Gaussian of `sigma` texels (u wraps round the dome, v clamps)."""
    r = int(math.ceil(3 * sigma))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    out = np.asarray(a, np.float64)
    pad = np.concatenate([out[:, -r:], out, out[:, :r]], axis=1)
    out = sum(k[i] * pad[:, i:i + out.shape[1]] for i in range(2 * r + 1))
    pad = np.concatenate([np.repeat(out[:1], r, 0), out, np.repeat(out[-1:], r, 0)], axis=0)
    return sum(k[i] * pad[i:i + out.shape[0]] for i in range(2 * r + 1))


def _wrap_resize(img, size, resample):
    """`img` (h, w, 3 float) resized to `size` (w, h) as a picture that wraps round in u: resized between copies of its own
    other edge, so the two edges meet (a plain resize clamps at the edges and leaves a seam where the dome closes)."""
    from PIL import Image
    w0, (w1, h1) = img.shape[1], size
    pad = max(8, w0 // 16)
    big = np.concatenate([img[:, -pad:], img, img[:, :pad]], axis=1)
    pw = int(round(pad * w1 / w0))
    out = np.asarray(Image.fromarray(np.uint8(np.clip(big, 0, 255))).resize((w1 + 2 * pw, h1), resample), np.float64)
    return out[:, pw:pw + w1]


def dome_clouds(img, dome, fade_at=0.90, fade_width=0.05, blur=0.0, wrap=False):
    """`img` (RGB float) with the clouds of `dome`, the same size: each texel by how much the dome differs from its own broad light there, in
    brightness and a little in colour, so the colours stay `img`'s; none from the dome's hills down (v past `fade_at`, ramped over
    `fade_width`: a dome whose hills stand higher takes a lower one). `blur` (texels): the clouds' detail softened, for a dome with
    crisp cloud edges (cfg "sky" "clouds_fade", "clouds_blur"; the defaults are Tokyo's)."""
    from PIL import Image
    h, w = dome.shape[:2]
    if wrap:
        # (cfg "sky" "clouds_wrap") the broad light wraps round in u too: the clamped one differed either side of the
        # dome's seam, and the clouds' ratio to it drew a vertical seam in the sky
        broad = _wrap_resize(_wrap_resize(dome, (24, 12), Image.BICUBIC), (w, h), Image.BICUBIC)
    else:
        broad = np.asarray(Image.fromarray(np.uint8(dome)).resize((24, 12), Image.BICUBIC).resize((w, h), Image.BICUBIC), np.float64)
    if blur:
        dome = _blur(dome, blur)
    lum, lum0 = dome.mean(2), np.maximum(broad.mean(2), 1.0)
    fade = np.clip((fade_at - (np.arange(h) + 0.5)[:, None] / h) / fade_width, 0, 1)
    ratio = 1 + (np.clip(lum / lum0, 0.45, 1.9) - 1) * fade
    tint = (dome / np.maximum(lum[..., None], 1)) / np.maximum(broad / lum0[..., None], 1e-3)
    tint = 1 + (np.clip(tint, 0.6, 1.8) - 1) * fade[..., None]
    return img * ratio[..., None] * tint ** 0.6


def sky_image(cfg, donor=None):
    """RGBA picture of the dusk sky for the donor's dome: cfg["sky"]'s colours by elevation, a warm horizon towards the
    sun (cfg["sun"]) and a cooler one away from it; seamless in u. With `donor` and cfg["sky"]["clouds"], its Sunset dome's clouds on them."""
    s = cfg["sky"]
    w, h = SKY_SIZE
    v = ((np.arange(h) + 0.5) / h)[:, None]
    u = ((np.arange(w) + 0.5) / w)[None, :]
    usun = (DOME_U0 + cfg["sun"]["azimuth"] / 360.0) % 1.0
    du = np.abs(((u - usun) + 0.5) % 1.0 - 0.5)                  # 0 towards the sun, 0.5 away
    toward = np.exp(-(du / 0.16) ** 2)
    away = np.clip((du - 0.25) / 0.25, 0, 1)
    c = lambda k: np.array(s[k], float)[None, None, :]
    t = np.clip(v / 0.98, 0, 1)[..., None]
    upper = c("zenith") + (c("middle") - c("zenith")) * np.clip(t / 0.5, 0, 1)
    horizon = c("horizon") + (c("sun_horizon") - c("horizon")) * toward[..., None] \
        + (c("away_horizon") - c("horizon")) * away[..., None]
    k = np.clip((t - 0.5) / 0.5, 0, 1) ** 1.5
    img = upper * (1 - k) + horizon * k
    img = np.broadcast_to(img, (h, w, 3))
    if donor is not None and s.get("clouds"):
        # (cfg "sky" "dome": (environment, model) of another FM4 dome whose clouds the sky takes, e.g. an overcast one)
        dome = dome_picture_any(*s["dome"], (w, h), wrap=bool(s.get("clouds_wrap"))) if s.get("dome") else \
            dome_picture(donor, (w, h))
        if s.get("clouds_stretch"):
            # (a dome with hills baked in high: its cloud part, v 0 .. clouds_stretch, spread over the whole sky, so the
            # clouds reach the horizon and the hills are never read)
            vt = (np.arange(h) + 0.5) / h
            src = np.clip(np.minimum(vt / 0.98, 1.0) * s["clouds_stretch"] * h - 0.5, 0, h - 1)
            y0 = np.floor(src).astype(int)
            y1 = np.minimum(y0 + 1, h - 1)
            f = (src - y0)[:, None, None]
            dome = dome[y0] * (1 - f) + dome[y1] * f
        if s.get("clouds_fade") or s.get("clouds_blur") or s.get("clouds_wrap"):
            fa, fw = s.get("clouds_fade", (0.90, 0.05))
            img = dome_clouds(img, dome, fa, fw, s.get("clouds_blur", 0.0), bool(s.get("clouds_wrap")))
        else:
            img = dome_clouds(img, dome)
    if s.get("gain"):
        # (cfg "sky" "gain": an (r, g, b) factor on the finished picture, e.g. to keep a sky's colour as an earlier
        # encoding showed it)
        img = img * np.array(s["gain"], float)[None, None, :]
    out = np.empty((h, w, 4))
    out[..., :3] = np.clip(img, 0, 255)
    out[..., 3] = 255
    return out


def fm1_sky_image(cfg, src):
    """RGBA picture for the donor's dome from FM1's own sky texture (cfg "sky" "fm1": a texture name of the track's pack):
    its rows top (zenith) to bottom (horizon) over the dome's v, x a gain from "gain_top" at the zenith to
    "gain_horizon" at the horizon, the dome's bottom (v > 0.98) its last row; resized to SKY_SIZE."""
    from PIL import Image
    s = cfg["sky"]
    arc = f1.Archive("QuickPreview1.xb2", src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2"))
    ent = next(i for i, e in enumerate(arc.entries) if e["name"].endswith(s["fm1"]))
    fmt, w, h, lv = texture_chain(arc.data(ent))
    pic = decode_dxt_np(lv[0], w, h, fmt)[..., :3].astype(np.uint8)
    W, H = SKY_SIZE
    pic = np.asarray(Image.fromarray(pic).resize((W, int(round(H * 0.98))), Image.LANCZOS), np.float64)
    img = np.vstack([pic, np.repeat(pic[-1:], H - len(pic), 0)])
    v = ((np.arange(H) + 0.5) / H)[:, None, None]
    gain = s.get("gain_top", 1.0) + (s.get("gain_horizon", 1.0) - s.get("gain_top", 1.0)) * np.clip(v / 0.98, 0, 1)
    out = np.empty((H, W, 4))
    out[..., :3] = np.clip(img * gain, 0, 255)
    out[..., 3] = 255
    return out


def track_settings(cfg, donor_media, rep, borrowed):
    """The donor's TrackSettings of time of day `donor_tod` (Suzuka's Sunset) with the environment's overrides."""
    tod = cfg["donor_tod"]
    d = ci(donor_media, f"TrackSettings{tod}.xml" if tod else "TrackSettings.xml").read_text(encoding="latin-1")
    keep = []
    over = dict(cfg.get("settings_override", {}))
    if cfg.get("sun"):
        x, y, z = (-v for v in sun_vector(cfg))      # the direction the light travels
        over["ShadowLightDirection"] = {"x": f"{x:.6f}", "y": f"{y:.6f}", "z": f"{z:.6f}"}
    for tag, vals in over.items():
        m = re.search(rf"<{tag}\b([^>]*)/>", d)
        if not m:
            raise SystemExit(f"TrackSettings: no <{tag}> in the donor's file")
        attrs = "".join(f' {k}="{vals.get(k, v)}"' for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1)))
        d = d[:m.start()] + f"<{tag}{attrs}/>" + d[m.end():]
        keep.append(f"{tag} {vals}")
    for entry, tags in cfg.get("fog_override", {}).items():
        s0 = re.search(rf"<{entry}>.*?</{entry}>", d, re.S)
        blk = s0.group()
        for tag, vals in tags.items():
            m = re.search(rf"<{tag}\b([^>]*)/>", blk)
            attrs = "".join(f' {k}="{vals.get(k, v)}"' for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1)))
            blk = blk[:m.start()] + f"<{tag}{attrs}/>" + blk[m.end():]
        d = d[:s0.start()] + blk + d[s0.end():]
        keep.append(f"fog {entry} {tags}")
    borrowed.append(f"TrackSettings.xml = FM4 {cfg['donor']}'s time of day {tod} (Sunset) with ours: {'; '.join(keep)}")
    log(rep, f"TrackSettings.xml: FM4 {cfg['donor']}'s TrackSettings{tod or ''}.xml with {len(keep)} overrides")
    return d.encode("latin-1")


# Light under a roof (probes): FM4 lights a car from the track's probes, and its sky reflection followed them;
# the donor's open-air probe all along left the car shining with the dusk sky inside the dark tunnel. Under
# the tunnel's roof the probes are dimmed to ROOF_PROBE of the open-air one, ramped over ROOF_RAMP records.
ROOF_PROBE, ROOF_RAMP = 0.1, 3          # FM4's Bernese Alps: its darkest (tunnel) probes 6-9 % of its median


def roofed_waypoints(cfg, src, ai_pts):
    """Indices of the AI waypoints under FM1's tunnel roof (texture `tunnel_top` within 12 m straight above)."""
    arc = f1.Archive("QuickPreview1.xb2", src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2"))
    tri = []
    for m in f1.read_model(arc):
        if m.diffuse is None or m.length not in (24, 28) or "tunnel_top" not in arc.entries[m.diffuse]["name"]:
            continue
        pos, nrm, uv0, lm, tris, strip = mesh_arrays(m)
        T = np.array(tris)
        tri.append((pos[T[:, 0]], pos[T[:, 1]] - pos[T[:, 0]], pos[T[:, 2]] - pos[T[:, 0]]))
    if not tri:
        return set()
    v0, e1, e2 = (np.concatenate([t[k] for t in tri]) for k in range(3))
    # AI points (x, AI y, height) to FM4's frame (x, height, -AI y)
    pts = np.array([[p[0], p[2] + 1.0, -p[1]] for p in ai_pts])
    out = set()
    for i0 in range(0, len(pts), 200):
        t = _ray_first(pts[i0:i0 + 200], np.array([0.0, 1.0, 0.0]), v0, e1, e2)
        out |= {i0 + i for i in np.nonzero(t < 12.0)[0]}
    return out


def probes(cfg, donor_media, ai_pts, rep, borrowed, roofed=frozenset()):
    """Light probes (.sh) along the line: the donor's median probe at every 4th waypoint, its lateral spread; dimmed
    under the tunnel's roof (`roofed` waypoints, ROOF_PROBE)."""
    donor = next(p for p in sorted(Path(donor_media).iterdir()) if p.name.lower().endswith("_ribbon00.sh"))
    recs = fm3track.read_sh(donor.read_bytes())
    allp = np.array([p for _wp, ps in recs for p in ps])
    med = np.median(allp[:, 1:], axis=0)
    if cfg.get("probe_scale") is not None:
        med = med * cfg["probe_scale"]          # (a look's darker probes: a night)
    chis = sorted({round(p[0], 3) for _wp, ps in recs[:50] for p in ps})
    lat = [chis[0], chis[len(chis) // 2], chis[-1]] if len(chis) >= 3 else chis
    wps = list(range(0, len(ai_pts), 4))
    under = np.array([wp in roofed for wp in wps], float)
    # ramp: the share of the neighbouring records (ROOF_RAMP each side) under the roof
    k = np.ones(2 * ROOF_RAMP + 1) / (2 * ROOF_RAMP + 1)
    share = np.convolve(np.concatenate([under[-ROOF_RAMP:], under, under[:ROOF_RAMP]]), k, "valid")
    out = []
    under_roof = np.array(TUNNEL_PROBE) if cfg.get("tunnel_light") else med * ROOF_PROBE
    for wp, s in zip(wps, share):
        v_ = med + (under_roof - med) * float(s)
        out.append((wp, [tuple([c] + [float(v) for v in v_]) for c in lat]))
    borrowed.append(f"light probes: FM4 {donor.name}'s median probe along the line")
    log(rep, f"{cfg['env']}_ribbon00.sh: {len(out)} records, the median of FM4 {donor.name}; "
             f"{int(under.sum())} under the tunnel's roof" + ("" if cfg.get("tunnel_light") else f" at {ROOF_PROBE:g}"))
    return fm3track.write_sh(out)


def audio_files(cfg, rep, borrowed, ribbons=(0,)):
    """The donor's sound bank (under both names: the event project inside keeps the donor's, which the game asks for
    too), its music zones and reverb; no positional emitters or occlusion (they are the donor's
    places). Every ribbon of `ribbons` gets the donor ribbon 0's files under its own number."""
    env, d = cfg["env"], cfg["donor"]
    a4 = ci(fm3track.FM4_MEDIA, "audio", "tracks", d)
    out = OrderedDict()
    for f in sorted(a4.iterdir()):
        if f.is_file():
            out[f"Audio/Tracks/{env}/{f.name.lower()}"] = f.read_bytes()
            out[f"Audio/Tracks/{env}/{f.name.lower().replace(d.lower(), env.lower())}"] = f.read_bytes()
    rib = ci(a4, "ribbon_00")
    for f in sorted(rib.iterdir()):
        name = f.name.lower().replace(d.lower(), env.lower())
        data = f.read_text(encoding="latin-1")
        if name.endswith("occlusion.xml"):
            data = '<?xml version="1.0" ?>\r\n<TrackOcclusion >\r\n</TrackOcclusion>\r\n'
        elif name == f"{env.lower()}ribbon_00.xml":
            data = re.sub(r"\s*<Object .*?</Object>", "", data, flags=re.S)
        for r in ribbons:
            out[f"Audio/Tracks/{env}/ribbon_{r:02d}/{name.replace('ribbon_00', f'ribbon_{r:02d}')}"] = data.encode("latin-1")
    borrowed.append(f"audio: FM4 {d}'s bank, music zones and reverb (no emitters)")
    log(rep, f"audio: FM4 {d}'s bank and ribbon files ({len(out)} files; emitters and occlusion left out)")
    return out


# -- database ----------------------------------------------------------------------------------------------------
def string_id(table, name):
    return "_&%d" % (fm3track.key_hash(table) << 16 | fm3track.key_hash(name))


def _quickpreview(cfg, src, tag):
    """FM1's quickpreview.xml elements `tag` as dicts of their attributes (the file is not well-formed XML:
    <AIDriverModel Easy>; its elements are read one by one)."""
    qtext = src.mega_file(f"tracks\\{cfg['fm1'].lower()}\\quickpreview.xml").decode("latin-1")
    return [dict(re.findall(r'(\w+)="([^"]*)"', m.group(1))) for m in re.finditer(rf"<{tag}\b([^>]*?)/?>", qtext)]


def route_stage(cfg, src, ai_pts, n_real, rep):
    """A point-to-point route's stage on its closed line (cfg "open_line"): the start line `start_ahead` m ahead of
    FM1's front grid slot, the finish at waypoint `finish_wp` (FM1's painted line), both as fractions of the closed lap;
    `frac` turns FM1's fractions of its open line (its camera cuts and splits) into the lap's. {start_s, finish_s,
    start_wp, finish_wp, start, finish, lap, acc, frac}."""
    o = cfg["open_line"]
    P = np.array([(p[0], p[1]) for p in ai_pts])
    loop = np.vstack([P, P[:1]])
    seglen = np.linalg.norm(np.diff(loop, axis=0), axis=1)
    acc = np.concatenate([[0.0], np.cumsum(seglen)])
    lap = float(acc[-1])
    a, b = loop[:-1][:n_real - 1], loop[1:][:n_real - 1]
    ab = b - a
    grid_s = []
    for e in _quickpreview(cfg, src, "startpoint"):
        q = np.array([float(e["x"]), float(e["z"])])
        tt = np.clip(((q - a) * ab).sum(1) / np.maximum((ab * ab).sum(1), 1e-12), 0, 1)
        i = int(np.linalg.norm(a + ab * tt[:, None] - q, axis=1).argmin())
        grid_s.append(float(acc[i] + seglen[i] * tt[i]))
    start_s = max(grid_s) + o["start_ahead"]
    fw = o["finish_wp"]
    finish_s = float(acc[fw])
    start_wp = int(np.searchsorted(acc, start_s))
    open_acc = acc[:n_real]

    def frac(f):
        return round(float(np.interp(f * (n_real - 1), np.arange(n_real), open_acc)) / lap, 6)
    out = {"start_s": start_s, "finish_s": finish_s, "start_wp": start_wp, "finish_wp": fw, "lap": lap, "acc": acc,
           "start": round(start_s / lap, 6), "finish": round(finish_s / lap, 6), "frac": frac, "grid_s": grid_s}
    log(rep, f"route: the closed lap {lap:,.0f} m; the stage from {start_s:,.0f} m (waypoint {start_wp}, "
             f"{o['start_ahead']:g} m ahead of FM1's front grid slot) to the finish at waypoint {fw} ({finish_s:,.0f} m): "
             f"{finish_s - start_s:,.0f} m, StartLine {out['start']}, FinishLine {out['finish']}")
    return out


def db_rows(cfg, src, ai_pts, seg, rep, borrowed, route=None):
    import xml.etree.ElementTree as ET
    f4 = fm3track.ro(fm3track.FM4_DB)
    eid, tid = cfg["env_id"], cfg["track_id"]
    if eid in fm3track.FM4_PACK_ENVS or f4.execute("SELECT 1 FROM Environments WHERE Id=?", (eid,)).fetchone():
        raise SystemExit(f"environment id {eid} is FM4's")
    if any(p["env_id"] == eid and k != cfg["env"].lower() for k, p in fm3track.ENV_PORTS.items()):
        raise SystemExit(f"environment id {eid} is another port's")
    if f4.execute("SELECT 1 FROM Tracks WHERE id=?", (tid,)).fetchone():
        raise SystemExit(f"FM4 already has Tracks row {tid}")
    out = OrderedDict()
    env = OrderedDict(rows(f4, "SELECT * FROM Environments WHERE Id=?", (cfg["donor_env_id"],))[0])
    env["Id"], env["MediaName"], env["ThumbImageName"] = eid, cfg["env"], cfg["thumb"]
    for c in ("DisplayName", "ShortDisplayName", "Location", "Description"):
        env[c] = string_id("Environments", f"IDS_{c}_{eid}")
    env["ImagePath"] = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos\\L_TRK_{cfg['thumb']}.tga"
    env["ShowOnMap"], env["MapX"], env["MapY"] = 0, 0.0, 0.0
    out["Environments"] = [env]
    if cfg.get("country"):
        # the track-select flag: Environments.CountryId -> List_Country.IconPath. A country FM4's list lacks gets a row
        # of its own (FM4's flag picture from its own flag set; the merge inserts it), its
        # name string IDS_Country_<id> (no text: FM4 shows the environment's Location, not the country name, there [I])
        c = cfg["country"]
        have = f4.execute("SELECT IconPath FROM List_Country WHERE CountryID=?", (c["id"],)).fetchone()
        icon = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Country_Flags\\L_FLA_{c['flag']}_flag.tga"
        if have is None:
            out["List_Country"] = [OrderedDict([("CountryID", c["id"]),
                                                ("Country", string_id("List_Country", f"IDS_Country_{c['id']}")),
                                                ("RegionID", c["region"]), ("IconPath", icon)])]
        elif have[0] != icon:
            raise SystemExit(f"country {c['id']} is FM4's, with another flag ({have[0]})")
        env["CountryId"] = c["id"]
        log(rep, f"country: {c['id']} ({c['flag']}'s flag){'' if have else ', a List_Country row of its own'}")
    # (cfg "etod_from": (environment, index) of the FM4 row whose label, icon and temperature the row takes)
    donor_tod = rows(f4, "SELECT * FROM EnvironmentTimeOfDay WHERE EnvironmentId=? AND TimeOfDayIndex=?",
                     tuple(cfg.get("etod_from", (cfg["donor_env_id"], cfg["donor_tod"]))))[0]
    etod = OrderedDict(donor_tod)
    etod["Id"], etod["EnvironmentId"], etod["TimeOfDayIndex"] = cfg["etod_id"], eid, cfg.get("tod_index", 0)
    out["EnvironmentTimeOfDay"] = [etod]
    borrowed.append(f"EnvironmentTimeOfDay: the donor's Sunset row (its label, icon, temperature {etod['Temperature']})")
    offer = 0x4D53091000000000 | cfg["offer"]
    out["ContentOffers"] = [OrderedDict([
        ("ID", f"{offer:016X}"), ("OfferId", offer), ("DisplayName", env["DisplayName"]),
        ("Description", env["Description"]), ("PubOfferingID", cfg["offer"]), ("LicenseLevel", 1), ("LicenseMask", 0),
        ("IsDLC", 1), ("ImagePath", ""), ("ThumbPath", ""), ("IsInstalled", 0), ("IsPurchased", 0), ("IsVIP", 0),
        ("Hidden", 1), ("IsALaCarte", 0), ("SeasonPassOffer", 0)])]
    # the pack's own id (FM4 disc's MAX(Id) + 1 + offer gave Tokyo 5520, a car port's: car id x 10)
    out["ContentOffersMapping"] = [OrderedDict([("Id", fm3track.mapping_id(cfg["offer"])), ("OfferId", offer),
                                                ("ContentId", eid), ("ContentType", 3)])]
    t = OrderedDict(rows(f4, "SELECT * FROM Tracks WHERE id=?", (cfg["donor_track"],))[0])
    t["id"] = tid
    t["DisplayName"] = string_id("Tracks", f"IDS_DisplayName_{tid}")
    t["ShortDisplayName"] = string_id("Tracks", f"IDS_ShortDisplayName_{tid}")
    t.update({"MediaName": cfg["env"], "RibbonIndex": 0, "ReverseIndex": 0, "Length": cfg["length"],
              "DefaultStartGridPositionsId": tid, "FlyingStartPosId": tid,
              "Logo": f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos\\L_TRK_{cfg['thumb']}.tga",
              "LogoSmall": f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos_SM\\L_TRK_{cfg['thumb']}.tga",
              "MiniRibbonPath": f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Mini_Track_Ribbons\\RIB_{cfg['thumb']}1.tga",
              "IsRealWorld": 0, "IsReverse": 0, "IsHomespace": 0, "Active": 1, "ContentId": 0, "IsPurchased": 1,
              "IsInstalled": 1, "RibbonConfiguration": 0, "CarsPerUniverse": 0, "StartLine": 0.0, "FinishLine": 1.0,
              "XMirror321": 0, "EnvironmentId": eid, "SatImageName": str(tid), "MPSortOrder": t["MPSortOrder"] + 50})
    out["Tracks"] = [t]
    borrowed.append(f"Tracks: FM4 track {cfg['donor_track']}'s row for FM4's own columns (rich presence, lap counts, "
                    f"winnings scale, pit profile)")
    # the start grid: FM1's eight start points (quickpreview.xml, mesh frame: AI x, height, AI y) projected onto the
    # AI line from its first waypoint (the start line); FM4 lists 16 slots, the last rows' spacing continued
    # (FM1's file is not well-formed XML: <AIDriverModel Easy>; its elements are read one by one)
    qtext = src.mega_file(f"tracks\\{cfg['fm1'].lower()}\\quickpreview.xml").decode("latin-1")

    class _E(dict):
        get = dict.get
    elems = lambda tag: [_E(re.findall(r'(\w+)="([^"]*)"', m.group(1)))
                         for m in re.finditer(rf"<{tag}\b([^>]*?)/?>", qtext)]
    sp = sorted(elems("startpoint"), key=lambda e: int(e.get("pos")))
    P = np.array([(p[0], p[1]) for p in ai_pts])
    seglen = np.linalg.norm(np.diff(np.vstack([P, P[:1]]), axis=0), axis=1)
    acc = np.concatenate([[0.0], np.cumsum(seglen)])
    lap = acc[-1]
    loop = np.vstack([P, P[:1]])
    grid = []
    for e in sp:
        q = np.array([float(e.get("x")), float(e.get("z"))])
        a, b = loop[:-1], loop[1:]
        ab = b - a
        tt = np.clip(((q - a) * ab).sum(1) / np.maximum((ab * ab).sum(1), 1e-12), 0, 1)
        proj = a + ab * tt[:, None]
        i = int(np.linalg.norm(proj - q, axis=1).argmin())
        s = acc[i] + seglen[i] * tt[i]
        u = ab[i] / max(seglen[i], 1e-9)
        right = np.array([u[1], -u[0]])
        back = lap - s if s > lap / 2 else -s
        if route is not None:
            back = route["start_s"] - s           # (a stage: from its own start line)
        grid.append([back, float(((q - proj[i]) * right).sum()), 0.0])
    for k in range(len(grid), 16):
        b2, b4 = grid[k - 2], grid[k - 4]
        grid.append([b2[0] + (b2[0] - b4[0]), b2[1], b2[2]])
    gid = tid if route is None else cfg["open_line"]["stage_track_id"]
    out["StartGridPositions"] = [OrderedDict([("id", gid), ("StartIndex", k), ("MetersBackFromStartLine", round(b, 6)),
                                              ("MetersRightOfCenterLine", round(r, 6)), ("Yaw", round(y, 6))])
                                 for k, (b, r, y) in enumerate(grid)]
    log(rep, "start grid (m back, m right): " + ", ".join(f"({b:.1f}, {r:.1f})" for b, r, _y in grid[:8]))
    # splits: FM1's quickpreview.xml
    splits = [float(e.get("point")) for e in elems("split")]
    out["SplitPoints"] = [OrderedDict([("ID", fm3track.pack_row_id(cfg["offer"], k + 1)), ("TrackId", tid), ("Split", s)])
                          for k, s in enumerate(splits)]
    out["TurnSections"] = [OrderedDict([("TrackId", tid), ("Begin", round(a / seg["iTrackLength"][0], 3)),
                                        ("End", round(b / seg["iTrackLength"][0], 3)),
                                        ("Apex", round(x / seg["iTrackLength"][0], 3))])
                           for a, x, b, ty in zip(seg["iStart"], seg["iApex"], seg["iEnd"], seg["iTurnType"])
                           if ty not in (0, -1)]
    m = next(iter(elems("AIMerge")), None)
    if m is not None:
        out["TrackStartingMerges"] = [OrderedDict([("Tracks_id", tid), ("WaypointsToFirstMerge", int(m.get("WaypointsToFirst"))),
                                                   ("WaypointsBeforeCorner", int(m.get("WaypointsBeforeCorner"))),
                                                   ("WaypointsBetweenMerges", int(m.get("WaypointsBetweenMerges"))),
                                                   ("MaxStartOfflineDistance", 1.5)])]
    # a flying start 150 m before the line, on it, heading along it (FM4's frame: x, height, z = AI y)
    k = min(range(len(ai_pts)), key=lambda i: abs(acc[i] - (lap - 150.0)))
    p0, p1 = ai_pts[k], ai_pts[(k + 1) % len(ai_pts)]
    hd = np.array([p1[0] - p0[0], p1[2] - p0[2], p1[1] - p0[1]])
    hd = hd / np.linalg.norm(hd)
    out["FlyingStartPositions"] = [OrderedDict([("id", tid), ("PosX", p0[0]), ("PosY", p0[2] + 0.6), ("PosZ", p0[1]),
                                                ("HeadingX", float(hd[0])), ("HeadingY", float(hd[1])),
                                                ("HeadingZ", float(hd[2])), ("Speed", 70.0)])]
    pit = cfg.get("pit")
    if pit:
        f, l, c = pit["merge"]
        out["TrackPittingZones"] = [OrderedDict([("Tracks_id", tid), ("SpeedLimit", float(pit["speed"])),
                                                 ("EnterFirstMergeWP", f), ("EnterLastMergeWP", l),
                                                 ("EnterMergeCompleteWP", c), ("ExitMergeWP", pit["exit_merge"]),
                                                 ("ExitMergeCompleteWP", -1)])]
    if route is not None:
        stage_rows(cfg, out, route, ai_pts, splits, rep)
    log(rep, f"database: Environments {eid}, EnvironmentTimeOfDay {cfg['etod_id']}, offer {cfg['offer']}, Tracks {tid}, "
             f"16 grid slots, {len(splits)} splits, {len(out['TurnSections'])} turn sections (the AI segments), start "
             f"merges, a flying start" + (", a pit zone" if pit else ""))
    return out


def stage_rows(cfg, out, route, ai_pts, splits, rep):
    """db_rows' tables for a point-to-point route (cfg "open_line"), in place: the closed base lap hidden (Active 0, as
    FM4's debug, test and homespace rows) and a stage on it (RibbonConfiguration 2, RibbonIndex 1 on ReverseIndex 0: the
    base ribbon's visibility, collision and probes) from route's start to its finish; FM1's splits as base-lap fractions
    (the base's all, the stage's those inside it), the turn sections inside the stage, the grid (db_rows: from the
    stage's start line) and a flying start 150 m before it under the stage's id."""
    tid, sid = cfg["track_id"], cfg["open_line"]["stage_track_id"]
    base = out["Tracks"][0]
    base.update({"Active": 0, "Length": int(round(route["lap"])), "DefaultStartGridPositionsId": sid,
                 "FlyingStartPosId": sid})
    st = OrderedDict(base)
    st.update({"id": sid, "DisplayName": string_id("Tracks", f"IDS_DisplayName_{sid}"),
               "ShortDisplayName": string_id("Tracks", f"IDS_ShortDisplayName_{sid}"), "RibbonIndex": 1, "ReverseIndex": 0,
               "Active": 1, "RibbonConfiguration": 2, "StartLine": route["start"], "FinishLine": route["finish"],
               "Length": cfg["length"], "QuickRaceLapCount": 1, "QuickRaceLapCountKinect": 1,
               "MiniRibbonPath": f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Mini_Track_Ribbons\\RIB_{cfg['thumb']}2.tga",
               "SatImageName": str(sid), "MPSortOrder": base["MPSortOrder"] + 1})
    out["Tracks"].append(st)
    fr = [route["frac"](s) for s in splits]
    inside = [s for s in fr if route["start"] < s < route["finish"]]
    out["SplitPoints"] = ([OrderedDict([("ID", fm3track.pack_row_id(cfg["offer"], k + 1)), ("TrackId", tid), ("Split", s)])
                           for k, s in enumerate(fr)]
                          + [OrderedDict([("ID", fm3track.pack_row_id(cfg["offer"], 100 + k + 1)), ("TrackId", sid), ("Split", s)])
                             for k, s in enumerate(inside)])
    out["TurnSections"] += [OrderedDict(r, TrackId=sid) for r in out["TurnSections"]
                            if route["start"] <= r["Begin"] and r["End"] <= route["finish"] and r["Begin"] < r["End"]]
    if out.get("TrackStartingMerges"):
        out["TrackStartingMerges"] += [OrderedDict(r, Tracks_id=sid) for r in out["TrackStartingMerges"]]
    acc = route["acc"]
    k = int(np.abs(acc[:len(ai_pts)] - (route["start_s"] - 150.0)).argmin())
    p0, p1 = ai_pts[k], ai_pts[(k + 1) % len(ai_pts)]
    hd = np.array([p1[0] - p0[0], p1[2] - p0[2], p1[1] - p0[1]])
    hd = hd / np.linalg.norm(hd)
    out["FlyingStartPositions"] = [OrderedDict([("id", sid), ("PosX", p0[0]), ("PosY", p0[2] + 0.6), ("PosZ", p0[1]),
                                                ("HeadingX", float(hd[0])), ("HeadingY", float(hd[1])),
                                                ("HeadingZ", float(hd[2])), ("Speed", 70.0)])]
    log(rep, f"stage rows: base {tid} hidden (Active 0, {route['lap']:,.0f} m), stage {sid} (RibbonConfiguration 2, "
             f"{route['start']}-{route['finish']}); splits {fr} ({len(inside)} in the stage); "
             f"{sum(1 for r in out['TurnSections'] if r['TrackId'] == sid)} turn sections in the stage; the grid and the flying "
             f"start ({acc[k] - route['start_s']:+.0f} m) under {sid}")


# -- the pit lane ---------------------------------------------------------------------------------------------------
# FM4's .pit (an MLP file, big-endian; Suzuka's / Bernese Alps' as the pattern [V]): TrackName,
# TrackData (4 ints, 0), two trigger lines (pitentrancespline / pitexitspline, 2 points each), the path in (pitin: from
# the racing line to the lane's start), out (pitout: the lane's end back onto the line), a drive-through (pitabort:
# start to end of the lane) and per box N pitparkinN (lane start to box N) / pitparkoutN (box N to the lane's end);
# points (x, height, AI y). FM4 reads boxes 1-8 only [V: the loader sub_82AA8628 walks the spline-name table at
# 0x82184EB0, indices 6-26 = pitentrancespline .. pitparkout8]. With a TrackPittingZones row (db_rows: speed limit,
# the waypoints where the AI merge in and out).
PIT_SLIDE = 12            # lane points (2 m apart) over which a box path leaves / rejoins the lane (FM4's own: 41-90 m)


def pit_file(cfg, geo, rep):
    """The .pit of cfg['pit']: the paths in cfg['pit']['paths'] (a JSON beside this file: points (x, AI y) 2 m apart,
    made by our own routing over the built collision), on the AI line's height."""
    pit = cfg["pit"]
    P = json.loads((Path(__file__).with_name(pit["paths"])).read_text())
    aixy = np.c_[geo["fWaypointX"], geo["fWaypointY"]]
    aiz = np.array(geo["fWaypointZ"])

    def on_ground(pts):
        return [(float(p[0]), float(aiz[int(np.argmin(np.hypot(*(aixy - p).T)))]), float(p[1])) for p in np.asarray(pts, float)]
    lane = np.array(P["lane"], float)
    pitin, pitout = list(np.array(P["pitin"], float)), list(np.array(P["pitout"], float))
    # the paths meet exactly: pitin ends on the lane's first point, pitout starts on its last
    if np.linalg.norm(pitin[-1] - lane[0]) > 0.3:
        pitin.append(lane[0])
    pitin[-1] = lane[0]
    if np.linalg.norm(pitout[0] - lane[-1]) > 0.3:
        pitout.insert(0, lane[-1])
    pitout[0] = lane[-1]
    ss = lambda t: t * t * (3 - 2 * t)
    ins, outs = [], []
    for k, b in enumerate(np.array(P["boxes"], float), 1):
        i = int(np.argmin(np.hypot(*(lane - b).T)))
        off = b - lane[i]
        a0 = max(i - PIT_SLIDE, 1)
        slide_in = [lane[a0 + j] + off * ss(j / (i - a0)) for j in range(i - a0 + 1)]
        e0 = min(i + PIT_SLIDE, len(lane) - 2)
        slide_out = [lane[i + j] + off * (1 - ss(j / (e0 - i))) for j in range(e0 - i + 1)]
        ins.append((f"pitparkin{k}", list(lane[:a0]) + slide_in))
        outs.append((f"pitparkout{k}", slide_out + list(lane[e0 + 1:])))
    flat = lambda pts: [c for p in on_ground(pts) for c in p]
    name = f"{cfg['env'].lower()}out_00"
    fields = [("TrackName", "char", 1, len(name), name), ("TrackData", "int", 1, 4, [0, 0, 0, 0]),
              ("pitentrancespline", "float", 3, 2, flat(P["gate_in"])), ("pitexitspline", "float", 3, 2, flat(P["gate_out"])),
              ("pitin", "float", 3, len(pitin), flat(pitin)), ("pitout", "float", 3, len(pitout), flat(pitout)),
              ("pitabort", "float", 3, len(lane), flat(lane))]
    fields += [(nm, "float", 3, len(p), flat(p)) for nm, p in ins]
    fields += [(nm, "float", 3, len(p), flat(p)) for nm, p in outs]
    L = lambda a: float(np.linalg.norm(np.diff(np.asarray(a, float), axis=0), axis=1).sum())
    log(rep, f"pit lane: {cfg['env']}_00.pit from {pit['paths']} (in {L(pitin):.0f} m, lane {L(lane):.0f} m, out "
             f"{L(pitout):.0f} m, {len(ins)} boxes); TrackPittingZones speed limit {pit['speed']:g} m/s, merges "
             f"{pit['merge']}, exit {pit['exit_merge']}")
    return write_mlp(fields)


# -- UI art -------------------------------------------------------------------------------------------------------
# -- looks: one track, its objects drawn with other textures per layout (cfg "lightmaps", "look2") -------------------
# FM4 shares a track's render objects and lightmaps between its times of day; a layout (ribbon) has a .pvs of its own,
# and a .pvs model record carries the model's texture slots. So a second look of the same track is a second pair of
# layouts (a hidden base lap and its stage, cfg "look2" ribbons) whose .pvs points the same objects at other lightmaps
# and another sky, with its own TrackSettings, car cube and probes per ribbon. cfg "lightmaps" / look2 "lightmaps": what a
# look draws in place of FM1's lightmaps: {"fm1": None (FM1's own) | {"kind": "solid", "rgb"} | {"kind": "bake", ...},
# "white": rgb of the glow surfaces' white lightmap (lit rooms, lamp heads) or None, "trees": a scale of the tree-card
# ramp or None}.
def looks(cfg):
    """[{look, base, stage, track_id, stage_track_id, cfg, lightmaps}] of cfg: its own layout(s), then cfg "look2"'s."""
    o = cfg.get("open_line")
    out = [{"look": 0, "base": 0, "stage": 1 if o else None, "track_id": cfg["track_id"],
            "stage_track_id": o["stage_track_id"] if o else None, "cfg": cfg, "lightmaps": cfg.get("lightmaps") or {}}]
    l2 = cfg.get("look2")
    if l2:
        b, s = l2["ribbons"]
        out.append({"look": 1, "base": b, "stage": s, "track_id": l2["track_id"], "stage_track_id": l2["stage_track_id"],
                    "cfg": dict(cfg, **l2.get("cfg", {})), "lightmaps": l2.get("lightmaps") or {}})
    return out


# The bake (cfg lightmaps "fm1" kind "bake"): each lightmapped vertex's light from the sky it sees (BAKE_DIRS: the zenith
# and six directions 30 degrees up, cosine-weighted, rays BAKE_REACH m against the opaque scene) and an optional sun
# (one ray), interpolated over the lightmap's charts; a lightmap texel is read through FM4's gamma curve and lights as
# lerp(DarkColor, LightColor, it) (sign section), so the bake writes the curve's inverse of the light it wants.
BAKE_DIRS = [(0.0, 1.0, 0.0)] + [(math.cos(math.radians(30)) * math.cos(a), math.sin(math.radians(30)),
                                  math.cos(math.radians(30)) * math.sin(a)) for a in np.radians(np.arange(0, 360, 60))]
BAKE_REACH = 40.0            # m: a sky ray that hits nothing this far sees the sky
BAKE_CELL = 16.0             # m: the scene's triangles binned in cells this big for the rays
BAKE_LIFT = 0.15             # m: a ray starts this far out along its vertex's normal


def _bake_bins(S):
    """{(i, k): triangle indices} of the opaque scene triangles by the BAKE_CELL cells their x / z box touches."""
    keep = np.nonzero(S["opq"])[0]
    lo, hi = S["lo"][keep], S["hi"][keep]
    i0, i1 = np.floor(lo[:, 0] / BAKE_CELL).astype(int), np.floor(hi[:, 0] / BAKE_CELL).astype(int)
    k0, k1 = np.floor(lo[:, 2] / BAKE_CELL).astype(int), np.floor(hi[:, 2] / BAKE_CELL).astype(int)
    bins = collections.defaultdict(list)
    for t, a, b, c, d in zip(keep, i0, i1, k0, k1):
        for i in range(a, b + 1):
            for k in range(c, d + 1):
                bins[(i, k)].append(t)
    return {k: np.array(v) for k, v in bins.items()}


def bake_visibility(S, bins, P, dirv, reach):
    """(n,) bool: whether each point of P (n, 3) sees past `reach` m along `dirv` (the opaque scene, binned)."""
    dirv = np.asarray(dirv, float) / np.linalg.norm(dirv)
    out = np.ones(len(P), bool)
    cell = np.floor(P[:, [0, 2]] / BAKE_CELL).astype(int)
    span = [int(math.ceil(abs(dirv[c]) * reach / BAKE_CELL)) for c in (0, 2)]
    order = np.lexsort((cell[:, 1], cell[:, 0]))
    keys, starts = np.unique(cell[order], axis=0, return_index=True)
    ends = np.r_[starts[1:], len(order)]
    for (ci, ck), a, b in zip(keys, starts, ends):
        sel = order[a:b]
        tris = [bins.get((ci + di * (1 if dirv[0] >= 0 else -1), ck + dk * (1 if dirv[2] >= 0 else -1)))
                for di in range(-1, span[0] + 2) for dk in range(-1, span[1] + 2)]
        tris = [t for t in tris if t is not None]
        if not tris:
            continue
        T = np.unique(np.concatenate(tris))
        t = _ray_first(np.ascontiguousarray(P[sel]), dirv, S["V0"][T], S["E1"][T], S["E2"][T], tmin=0.01)
        out[sel] = ~(t < reach)
    return out


_BAKE_WORKER = {}


def _bake_worker_init(S, bins, P):
    _BAKE_WORKER.update(S=S, bins=bins, P=P)


def _bake_worker_job(d, reach, idx):
    """(len(idx),) bool: which of the worker's points `idx` (whole BAKE_CELL cells) see past `reach` along `d`."""
    w = _BAKE_WORKER
    return bake_visibility(w["S"], w["bins"], w["P"][idx], d, reach)


_JOBS = None                 # build --jobs (None: the shared rule, scripts\data\jobcount.py)


def bake_jobs():
    """Worker processes for the bake: build --jobs, else the project's job-count rule (a worker holds the scene's ray
    triangles, their cell bins and the points: about 1.5 GB at the most with its cells' working arrays)."""
    if _JOBS:
        return max(1, int(_JOBS))
    import jobcount
    return jobcount.default_jobs(per_job=3 << 29)


def bake_chunks(P, nrm, d, n):
    """[index arrays] of the points facing `d`, whole BAKE_CELL cells kept together (a point's rays test its cell's
    triangles, so a chunk's results do not depend on the chunking), cut into about `n` chunks of similar size."""
    m = np.nonzero(nrm @ np.asarray(d, float) > 0)[0]
    if not len(m):
        return []
    cell = np.floor(P[m][:, [0, 2]] / BAKE_CELL).astype(np.int64)
    order = np.lexsort((cell[:, 1], cell[:, 0]))
    m, cell = m[order], cell[order]
    starts = np.r_[0, np.nonzero(np.any(np.diff(cell, axis=0) != 0, axis=1))[0] + 1]
    target = max(1, len(m) // max(1, n))
    out, a = [], 0
    for s in list(starts[1:]) + [len(m)]:
        if s - a >= target:
            out.append(m[a:s])
            a = s
    if a < len(m):
        out.append(m[a:])
    return out


def bake_rays(S, bins, P, nrm, dirs, jobs):
    """[(n,) bool] per (direction, reach) of `dirs`: which points see past the reach (those facing away: False). The
    directions' points in balanced chunks of whole cells (bake_chunks), about 4 a worker a direction, over `jobs`
    worker processes, each started once with the scene; the same values as one process."""
    tasks = [(k, idx) for k, (d, _r) in enumerate(dirs) for idx in bake_chunks(P, nrm, d, 4 * jobs)]
    S = {k: S[k] for k in ("V0", "E1", "E2")}          # (what the rays need: the workers get only that)
    args = ([dirs[k][0] for k, _i in tasks], [dirs[k][1] for k, _i in tasks], [i for _k, i in tasks])
    if jobs > 1 and len(tasks) > 1:
        from concurrent.futures import ProcessPoolExecutor
        with ProcessPoolExecutor(min(jobs, len(tasks)), initializer=_bake_worker_init, initargs=(S, bins, P)) as ex:
            res = list(ex.map(_bake_worker_job, *args))
    else:
        _bake_worker_init(S, bins, P)
        res = [_bake_worker_job(*a) for a in zip(*args)]
    vis = [np.zeros(len(P), bool) for _ in dirs]
    for (k, idx), r in zip(tasks, res):
        vis[k][idx] = r
    return vis


def sun_cone(sun, spread, n):
    """[unit vectors]: `sun` and `n` directions on a ring `spread` degrees round it (a sun disc's soft shadow edge)."""
    s = np.asarray(sun, float) / np.linalg.norm(sun)
    u = np.cross(s, [0.0, 1.0, 0.0] if abs(s[1]) < 0.9 else [1.0, 0.0, 0.0])
    u /= np.linalg.norm(u)
    v = np.cross(s, u)
    r = math.radians(spread)
    out = [s]
    for k in range(n):
        t = 2.0 * math.pi * k / n
        d = math.cos(r) * s + math.sin(r) * (math.cos(t) * u + math.sin(t) * v)
        out.append(d / np.linalg.norm(d))
    return out


def bake_vertex_fields(S, bins, pos, nrm, spec, sun):
    """(n, c) per vertex: the share of the sky it sees (cosine-weighted over BAKE_DIRS, 1 for open ground facing up);
    with a sun, N.L where the sun is seen (spec "sun_spread": averaged over sun_cone's rays, a soft edge); with spec
    "sky_power", last, the share it would see with nothing in the way (bake_light's occlusion curve). The light is
    linear in these (bake_light), so they are rasterised once and a change of the light's colours or levels recasts and
    rerasterises nothing. The rays (bake_rays) are cached on what they depend on only: the points, normals, directions,
    reaches and the scene (the soft sun's apart from the sky's, so a sun change recasts only the sun)."""
    P = np.ascontiguousarray(pos + nrm * BAKE_LIFT)
    D = np.array(BAKE_DIRS)
    w_all = np.maximum(D[:, 1], 0).sum()              # what open ground facing up gathers
    dirs = [(tuple(float(v) for v in d), float(spec.get("reach", BAKE_REACH))) for d in D]
    soft = bool(spec.get("sun") and sun is not None and spec.get("sun_spread"))
    if spec.get("sun") and sun is not None and not soft:
        dirs.append((tuple(float(v) for v in sun), float(spec.get("sun_reach", 200.0))))
    jobs = bake_jobs()
    scene_key = (BAKE_CELL, len(S["V0"]), S["V0"][::97])
    vis = _memo("bakevis", [bake_rays], lambda: bake_rays(S, bins, P, nrm, dirs, jobs),
                data_key=_bytes_key(P, nrm, dirs, *scene_key))
    acc = np.zeros(len(pos))
    for d, v in zip(D, vis[:len(D)]):
        acc += np.maximum(nrm @ d, 0.0) * v
    F = [acc / w_all]
    if len(vis) > len(D):
        F.append(np.maximum(nrm @ np.array(sun, float), 0.0) * vis[-1])
    if soft:
        sdirs = [(tuple(float(x) for x in d), float(spec.get("sun_reach", 200.0)))
                 for d in sun_cone(sun, float(spec["sun_spread"]), int(spec.get("sun_rays", 6)))]
        svis = _memo("bakesun", [bake_rays, sun_cone], lambda: bake_rays(S, bins, P, nrm, sdirs, jobs),
                     data_key=_bytes_key(P, nrm, sdirs, *scene_key))
        F.append(sum(np.maximum(nrm @ np.array(d), 0.0) * v for (d, _r), v in zip(sdirs, svis)) / len(sdirs))
    if spec.get("sky_power"):
        F.append(np.maximum(nrm @ D.T, 0.0).sum(1) / w_all)
    return np.stack(F, 1)


def bake_light(field, spec, sun):
    """(h, w, 3) linear light of a rasterised field (bake_vertex_fields' channels): ground + sky x the sky share (+ the
    sun x its N.L share), normalised so open ground facing up is spec "white" (default 1). spec "sky_power" p: the share
    of the open sky a point sees (its share over what it would see with nothing in the way) taken to the power p, so
    the foot of a wall, a narrow street or the ground under a roof darken more than the 7 rays alone give, an open wall or
    road not at all; spec "ground_occlusion" g: the ground's light scaled by 1 - g + g x that share too."""
    sky, ground = np.array(spec["sky"], float), np.array(spec["ground"], float)
    share = field[..., :1]
    gnd = ground
    if spec.get("sky_power"):
        free = field[..., -1:]
        ratio = np.clip(share / np.maximum(free, 1e-6), 0.0, 1.0)
        share = free * ratio ** float(spec["sky_power"])
        g = float(spec.get("ground_occlusion", 0.0))
        gnd = ground * (1.0 - g + g * ratio)
    light = gnd + sky * share
    norm = ground + sky
    if spec.get("sun") and sun is not None and field.shape[-1] > 1:
        light = light + np.array(spec["sun"], float) * field[..., 1:2]
        norm = norm + np.array(spec["sun"], float) * max(float(sun[1]), 0.0)
    return light / norm * spec.get("white", 1.0)


def _bake_raster_job(w, h, geoms, kept):
    """bake_raster of one lightmap (its field), and the texels `kept`'s charts cover (None without)."""
    field, _have = bake_raster(w, h, geoms)
    return field, (bake_raster(w, h, kept)[1] if kept else None)


def bake_rasters(tasks, jobs):
    """[(field, kept mask)] of [(w, h, geoms, kept)]: the lightmaps rasterised over `jobs` worker processes (batched:
    several lightmaps a call); the same values as one process."""
    if jobs > 1 and len(tasks) > 1:
        from concurrent.futures import ProcessPoolExecutor
        with ProcessPoolExecutor(min(jobs, len(tasks))) as ex:
            return list(ex.map(_bake_raster_job, *zip(*tasks), chunksize=max(1, len(tasks) // (8 * jobs))))
    return [_bake_raster_job(*t) for t in tasks]

def _gamma_inverse_np(x):
    """_gamma_inverse over an array."""
    x = np.asarray(x, float)
    return np.where(x < 0.0625, 4 * x, np.where(x < 0.125, 2 * (x + 0.0625), np.where(x < 0.5, x + 0.25, (x + 1) / 2)))


def bake_raster(w, h, geoms):
    """(h, w, c) float values in a lightmap of w x h from [(lm uv (n, 2), tris (m, 3), vertex values (n, c))]: each triangle
    sampled about two points a texel over its chart (barycentric), the texels averaged; the texels no chart covers filled
    from their neighbours (fill_unused)."""
    nc = next((g[2].shape[1] for g in geoms if len(g[1])), 1)
    acc = np.zeros((h, w, nc))
    cnt = np.zeros((h, w))
    bufs, held = [], [0]

    def flush():
        # the gathered samples into the texels, one bincount a channel (a bincount per chunk was most of a page's time)
        if bufs:
            flat = np.concatenate([b[0] for b in bufs])
            vv = np.concatenate([b[1] for b in bufs])
            for c in range(nc):
                acc[..., c] += np.bincount(flat, vv[:, c], minlength=w * h).reshape(h, w)
            cnt[...] += np.bincount(flat, minlength=w * h).reshape(h, w)
            bufs.clear()
            held[0] = 0
    for uv, T, L in geoms:
        if not len(T):
            continue
        px = uv * [w, h]
        a, b, c = px[T[:, 0]], px[T[:, 1]], px[T[:, 2]]
        size = np.maximum(np.linalg.norm(b - a, axis=1), np.maximum(np.linalg.norm(c - a, axis=1), np.linalg.norm(c - b, axis=1)))
        level = np.clip(np.ceil(np.log2(np.maximum(size * 2, 1))), 0, 9).astype(int)
        for lv in np.unique(level):
            n = 1 << lv
            i, j = np.mgrid[0:n + 1, 0:n + 1]
            keep = i + j <= n
            bu, bv = (i[keep] / n)[None, :], (j[keep] / n)[None, :]
            sel = np.nonzero(level == lv)[0]
            for s0 in range(0, len(sel), max(1, 400000 // bu.shape[1])):
                q = sel[s0:s0 + max(1, 400000 // bu.shape[1])]
                t0, t1, t2 = T[q, 0], T[q, 1], T[q, 2]
                xs = (1 - bu - bv) * px[t0, 0:1] + bu * px[t1, 0:1] + bv * px[t2, 0:1]
                ys = (1 - bu - bv) * px[t0, 1:2] + bu * px[t1, 1:2] + bv * px[t2, 1:2]
                val = (1 - bu - bv)[..., None] * L[t0][:, None, :] + bu[..., None] * L[t1][:, None, :] + bv[..., None] * L[t2][:, None, :]
                flat = (np.mod(np.floor(ys).astype(np.int64), h) * w + np.mod(np.floor(xs).astype(np.int64), w)).ravel()
                bufs.append((flat, val.reshape(-1, nc)))
                held[0] += len(flat)
                if held[0] > 8_000_000:
                    flush()
    flush()
    have = cnt > 0
    img = np.where(have[..., None], acc / np.maximum(cnt, 1)[..., None], 0.0)
    # (16 rounds: a chart's edge texels padded far enough for the bilinear and mip reads; the rest the covered mean)
    return fill_unused(img, have, rounds=16) if have.any() else img, have


def look_lightmaps(look, tex, rep, sun=None):
    """{lightmap texture id: texture info} that `look` draws in place of the objects' own (cfg lightmaps), new textures in
    `tex` (their files to the archive by the caller)."""
    spec = look["lightmaps"]
    out = {}
    if not spec:
        return out
    fm1 = spec.get("fm1")
    lm_keys = [(k, i) for k, i in tex.by_key.items() if len(k) == 3 and k[1] == "lightmap" and (isinstance(k[0], int) or
                                                                                 (isinstance(k[0], tuple) and k[0][:1] == ("atlas",)))]
    if fm1 and fm1["kind"] == "solid":
        s = tex.solid(fm1["rgb"])
        out.update({i["id"]: s for _k, i in lm_keys})
    elif fm1 and fm1["kind"] == "bake":
        S = _BAKE["scene"]
        # (keyed on the scene's triangles themselves: which meshes it holds follows the cfg, not only the FM1 track)
        bins = _memo("bakebins", [_bake_bins], lambda: _bake_bins(S), data_key=_bytes_key(S["lo"], S["hi"], S["opq"]))
        by_id = collections.defaultdict(list)
        for linfo, pos, nrm, lm, tri, names in _BAKE["geom"]:
            if linfo.get("id") is not None:
                by_id[linfo["id"]].append((pos, nrm, lm, tri, names))
        keep_re = fm1.get("keep_fm1")          # meshes that keep FM1's own light as well (a tunnel's lamps by day)
        # every lightmapped vertex in one pass (the rays' cells done once a direction), then split by lightmap
        todo = [(k, info, by_id[info["id"]]) for k, info in lm_keys if by_id.get(info["id"])]
        allp = np.vstack([g[0] for _k, _i, gs in todo for g in gs])
        alln = np.vstack([g[1] for _k, _i, gs in todo for g in gs])
        import time
        t0 = time.time()
        Fall = bake_vertex_fields(S, bins, allp, alln, fm1, sun)
        t1 = time.time()
        tasks, o_all = [], 0
        for k, info, gs in todo:
            geoms, kept = [], []
            for pos, nrm, lm, tri, names in gs:
                g = (lm, np.asarray(tri, np.int64).reshape(-1, 3), Fall[o_all:o_all + len(pos)])
                geoms.append(g)
                if keep_re and any(re.search(keep_re, n.lower()) for n in names):
                    kept.append(g)
                o_all += len(pos)
            tasks.append((info["w"], info["h"], geoms, kept))
        # the rasters depend on the geometry and the fields only (not the light's colours): cached on those
        rasters = _memo("bakeraster", [bake_rasters, _bake_raster_job, bake_raster],
                        lambda: bake_rasters(tasks, bake_jobs()),
                        data_key=_bytes_key([(w_, h_, [(g[0], g[1], g[2]) for g in gs_], [(g[0], g[1]) for g in kp_])
                                             for w_, h_, gs_, kp_ in tasks]))
        log(rep, f"look {look['look']}: the bake's rays, {len(allp):,} vertices x {len(BAKE_DIRS)} sky directions"
                 f"{' + the sun' if fm1.get('sun') else ''}: {t1 - t0:.0f} s; {len(tasks)} lightmaps rasterised: "
                 f"{time.time() - t1:.0f} s ({bake_jobs()} jobs)")
        for (k, info, gs), (field, mask) in zip(todo, rasters):
            light = bake_light(field, fm1, sun)
            if mask is not None:
                # FM1's own (night) light added on those meshes' texels, x keep_gain
                night = _BAKE["atlas"].get(k[0]) if isinstance(k[0], tuple) else None
                if night is None and isinstance(k[0], int):
                    r_ = texture_chain(tex.arc.data(k[0]))
                    night = decode_dxt_np(r_[3][0], r_[1], r_[2], r_[0]).astype(np.float64)
                if night is not None and night.shape[:2] == light.shape[:2]:
                    lin = _gamma_read(np.asarray(night, float)[..., :3] / 255.0)
                    light = light + np.where(mask[..., None], lin * np.array(fm1.get("keep_gain", (1.0, 1.0, 1.0))), 0.0)
            img = np.empty(light.shape[:2] + (4,))
            img[..., :3] = _gamma_inverse_np(np.clip(light, 0.0, 1.0)) * 255.0
            img[..., 3] = 255.0
            out[info["id"]] = tex.image(("look", look["look"], k), img)
        log(rep, f"look {look['look']}: {len(out)} lightmaps baked (sky {fm1['sky']}, ground {fm1['ground']}"
                 + (f", sun {fm1['sun']}" if fm1.get("sun") else "") + ")")
    if spec.get("white") is not None:
        w0 = tex.by_key.get(("white", "lightmap", False))
        if w0 is not None:
            out[w0["id"]] = tex.solid(spec["white"])
    if spec.get("trees") is not None:
        t0 = tex.by_key.get((TREE_LIGHT, "lightmap", False))
        if t0 is not None:
            img = tree_light_image().astype(np.float64)
            img[..., :3] = np.clip(img[..., :3] * spec["trees"], 0, 255)
            out[t0["id"]] = tex.image(("look", look["look"], "trees"), img)
    return out


def look_cube(c, donor_media):
    """The file of a look's prebaked car cube: cfg "cube_from" (FM4 environment folder, file name: another track's cube,
    e.g. an overcast one with no sun disc), else the donor's of the look's time of day."""
    if c.get("cube_from"):
        env, name = c["cube_from"]
        return ci(fm3track.FM4_MEDIA, "tracks", env, name)
    return ci(donor_media, f"staticcarcubemap{c['donor_tod']}.xpr" if c["donor_tod"] else "staticCarCubemap.xpr")


def cube_stops(d, stops):
    """FM4's staticCarCubemap.xpr (an XPR2 with one TXCM texture, fm3env.static_cube) with its fetch constant's
    exp_adjust moved by `stops` (each a factor of 2: a darker car cube for a night look); None: as it is."""
    if not stops:
        return d
    import fm3env
    magic, head, size, count = struct.unpack_from(">4sIII", d, 0)
    kind, off, rsize, _ = struct.unpack_from(">4sIII", d, 16)
    if magic != b"XPR2" or count != 1 or kind != b"TXCM" or rsize != 0x34:
        raise SystemExit(f"car cube: not a one-texture XPR2 cube ({magic!r}, {count} resources, {kind!r})")
    at = 12 + off + 0x1C + 12
    f = fm3env.Fetch(struct.unpack_from(">6I", d, at - 12))
    e = f.exp_adjust + int(stops)
    if not -32 <= e <= 31:
        raise SystemExit(f"car cube: exp_adjust {f.exp_adjust} {stops:+d} out of range")
    out = bytearray(d)
    struct.pack_into(">I", out, at, (f.dwords[3] & ~(0x3F << 13)) | ((e & 0x3F) << 13))
    return bytes(out)


def look_rows(cfg, out, lk, rep):
    """db_rows' tables for a second look (cfg "look2"), in place: its base and stage rows copied from the first look's
    (ids, RibbonIndex / ReverseIndex, the stage's names and map), and the first stage's grid, flying start, splits,
    turn sections and start merges under its ids."""
    tid0, sid0 = cfg["track_id"], cfg["open_line"]["stage_track_id"]
    tid, sid, b, s = lk["track_id"], lk["stage_track_id"], lk["base"], lk["stage"]
    rows0 = {r["id"]: r for r in out["Tracks"]}
    nb = OrderedDict(rows0[tid0], id=tid, RibbonIndex=b, ReverseIndex=b, DefaultStartGridPositionsId=sid,
                     FlyingStartPosId=sid, SatImageName=str(tid),
                     DisplayName=string_id("Tracks", f"IDS_DisplayName_{tid}"),
                     ShortDisplayName=string_id("Tracks", f"IDS_ShortDisplayName_{tid}"))
    ns = OrderedDict(rows0[sid0], id=sid, RibbonIndex=s, ReverseIndex=b, DefaultStartGridPositionsId=sid,
                     FlyingStartPosId=sid, SatImageName=str(sid), MPSortOrder=rows0[sid0]["MPSortOrder"] + 2,
                     DisplayName=string_id("Tracks", f"IDS_DisplayName_{sid}"),
                     ShortDisplayName=string_id("Tracks", f"IDS_ShortDisplayName_{sid}"),
                     MiniRibbonPath=rows0[sid0]["MiniRibbonPath"].replace(f"RIB_{cfg['thumb']}2", f"RIB_{cfg['thumb']}{s + 1}"))
    out["Tracks"] += [nb, ns]
    remap = {tid0: tid, sid0: sid}
    for table, col in (("StartGridPositions", "id"), ("FlyingStartPositions", "id"), ("TurnSections", "TrackId"),
                       ("TrackStartingMerges", "Tracks_id")):
        out[table] = list(out.get(table, [])) + [OrderedDict(r, **{col: remap[r[col]]}) for r in out.get(table, [])
                                                 if r[col] in remap]
    sp = out["SplitPoints"]
    base_k = max(r["ID"] for r in sp) + 1 - cfg["offer"] * 1000       # after the pack's rows, in its id block
    out["SplitPoints"] = sp + [OrderedDict(r, ID=fm3track.pack_row_id(cfg["offer"], base_k + k), TrackId=remap[r["TrackId"]])
                               for k, r in enumerate(r for r in sp if r["TrackId"] in remap)]
    log(rep, f"look {lk['look']} rows: base {tid} (ribbon {b}, hidden), stage {sid} (ribbon {s} on {b})")


def loading_xpr(cfg):
    """FM1's loading picture of the track: Load_<cfg "loading", default the track's folder name>.xpr (a track whose
    picture is named after its menu name, not its folder, gives "loading")."""
    return f"media/FrontEnd/Loading_Track_bkgd/Load_{cfg.get('loading', cfg['fm1'])}.xpr"


def xpr_picture(data):
    """RGBA (h, w, 4) of an original-Xbox XPR0 texture holding one linear DXT texture [V: Load_Tokyo.xpr: 'XPR0',
    total and header size, then the D3D resource: format dword at 0x18 (bits 8-15 the format, 0x0C DXT1, 0x0E
    DXT2/3, 0x0F DXT4/5; 20-23 / 24-27 log2 width / height), the data at the header's end]."""
    magic, total, hsize = struct.unpack_from("<4sII", data, 0)
    if magic != b"XPR0":
        raise ValueError("not an XPR0 file")
    fmtw = struct.unpack_from("<I", data, 0x18)[0]
    f = (fmtw >> 8) & 0xFF
    w, h = 1 << ((fmtw >> 20) & 0xF), 1 << ((fmtw >> 24) & 0xF)
    kind = {0x0C: "DXT1", 0x0F: "DXT5"}.get(f)
    if kind is None:
        raise ValueError(f"XPR0 format {f:#x}")
    rgba = f1.decode_dxt(data[hsize:], w, h, kind)
    return np.frombuffer(rgba, np.uint8).reshape(h, w, 4)


def logo_image(text, w, h):
    """A placeholder logo: the name in white with a dark outline on transparent (Windows' Arial Bold)."""
    from PIL import Image, ImageDraw, ImageFont
    ss = 4
    img = Image.new("RGBA", (w * ss, h * ss), (0, 0, 0, 0))
    dr = ImageDraw.Draw(img)
    lines = text.split("\n")
    size = int(h * ss * 0.8 / len(lines))
    font = None
    for name in ("arialbd.ttf", "Arial Bold.ttf", "DejaVuSans-Bold.ttf"):
        try:
            font = ImageFont.truetype(name, size)
            break
        except OSError:
            continue
    if font is None:
        font = ImageFont.load_default()
    while True:
        boxes = [dr.textbbox((0, 0), ln, font=font, stroke_width=size // 12) for ln in lines]
        tw = max(b[2] - b[0] for b in boxes)
        th = sum(b[3] - b[1] for b in boxes) + size // 6 * (len(lines) - 1)
        if (tw <= w * ss * 0.92 and th <= h * ss * 0.85) or size < 8:
            break
        size = int(size * 0.92)
        font = font.font_variant(size=size) if hasattr(font, "font_variant") else font
    y = (h * ss - th) / 2
    for ln, b in zip(lines, boxes):
        x = (w * ss - (b[2] - b[0])) / 2 - b[0]
        dr.text((x, y - b[1]), ln, font=font, fill=(255, 255, 255, 255), stroke_width=size // 12, stroke_fill=(20, 20, 20, 255))
        y += (b[3] - b[1]) + size // 6
    return img.resize((w, h), Image.LANCZOS)


def picture_logo(xpr, box):
    """RGBA PIL image of the neon logo inside FM1's loading picture (`box` = x0, y0, x1, y1 in its 1024 x 512): kept
    where red-dominant (the neon) or neutral bright (the white word), alpha from brightness over the dark sky,
    un-premultiplied against it; the picture's buildings in the box's lower right corner are cut away."""
    from PIL import Image
    pic = xpr_picture(xpr)[..., :3].astype(float)
    x0, y0, x1, y1 = box
    crop = pic[y0:y1, x0:x1]
    r, g, b = crop[..., 0], crop[..., 1], crop[..., 2]
    keep = ((r > g + 35) & (r > b + 25)) | ((crop.min(2) > 110) & (np.ptp(crop, axis=2) < 45))
    k = keep.copy()
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            k |= np.roll(np.roll(keep, dy, 0), dx, 1)
    a = np.clip((crop.max(2) - 45) / 110, 0, 1) * k
    h, w = a.shape
    a[int(h * 0.75):, int(w * 0.96):] = 0          # the lit buildings under the logo's right end
    bg = np.array([18, 20, 32.0])
    un = np.clip((crop - bg * (1 - a[..., None])) / np.maximum(a[..., None], 0.05), 0, 255)
    return Image.fromarray(np.dstack([un, a * 255]).astype(np.uint8), "RGBA")


# FM4's own track logos (32 in UI4\Logos\Track_Logos, 220 x 123): the drawn part's width is a median 0.62 of the slot,
# height 0.55, centred (the player's logo filled the slot and stood out as too big)
LOGO_W_FRAC, LOGO_H_FRAC = 0.62, 0.55


def place_logo(logo, w, h):
    """The logo's drawn part (alpha > 0) scaled, aspect kept, to LOGO_W_FRAC of a w x h slot (or LOGO_H_FRAC of its
    height, whichever is smaller), centred on a transparent canvas; resampled with premultiplied alpha (Lanczos)."""
    from PIL import Image
    a = np.asarray(logo)[..., 3]
    ys, xs = np.nonzero(a > 0)
    if len(xs):
        logo = logo.crop((int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1))
    lw, lh = logo.size
    s = min(LOGO_W_FRAC * w / lw, LOGO_H_FRAC * h / lh)
    nw, nh = max(1, round(lw * s)), max(1, round(lh * s))
    pm = np.asarray(logo, np.float64)
    pm[..., :3] *= pm[..., 3:4] / 255.0
    big = np.dstack([np.asarray(Image.fromarray(pm[..., c].astype(np.float32), "F").resize((nw, nh), Image.LANCZOS))
                     for c in range(4)])
    big = np.clip(big, 0, 255)
    rgb = np.where(big[..., 3:4] > 0.5, big[..., :3] * 255.0 / np.maximum(big[..., 3:4], 1e-3), 0)
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.paste(Image.fromarray(np.dstack([np.clip(rgb, 0, 255), big[..., 3]]).astype(np.uint8), "RGBA"),
              ((w - nw) // 2, (h - nh) // 2))
    return out


def ui_art(cfg, src, ai_pts, main, rep, borrowed, ribbons=1):
    """The menus' art for the thumb name: logos (placeholder text), the track map ribbons drawn from the AI line
    (scripts\\art\\track_ribbons.py), the track picture from FM1's own loading picture."""
    from PIL import Image
    import fm3env
    sys.path.insert(0, str(ROOT / "scripts" / "art"))
    import track_ribbons as tr
    import xds as xdsmod
    tz, tidx = fm3track.tex_zip()
    t = cfg["thumb"]
    # (ribbons > 1: a point-to-point route's stage, `ai_pts` its race span, drawn as an open line)
    closed = ribbons == 1
    line = tr.smooth(np.array([(p[0], p[1]) for p in ai_pts], float)) if closed else \
        tr.smooth(np.array([(p[0], p[1]) for p in ai_pts], float), closed=False)
    made = Counter()
    for folder, pat, tmpl, _src in fm3env.UI_SLOTS:
        name = pat.format(t=t, n=1)
        template = tz.read(tidx[f"{folder}/{tmpl}.xds".lower()])
        f = xdsmod.Xds(template).fetch
        short = folder.split("/")[-1]
        if "RIB_" in name:
            size = tr.SIZES.get(short) or tr.SIZES["Mini_Track_Ribbons"]
            img = tr.draw_ribbon(line, size) if closed else tr.draw_ribbon(
                line, size, closed=False, marker_on_line=bool(cfg.get("map_marker_on_line")))
            if img.size != (f.width, f.height):
                img = fm3env._fit(img, f.width, f.height)
            how = "map from the AI line"
            if short == "Mini_Track_Ribbons" and cfg.get("tile_clock"):
                # the tile's time-of-day clock, in the map's picture: track select's own sits at (4, 4) (F10 3053) on every track
                # and index 0 hides it, so this one can be elsewhere on this track alone
                cw, ch, cb = xdsmod.Xds(tz.read(tidx["ui4/common/clock.xds"])).decode_rgba()
                img = img.convert("RGBA")
                img.alpha_composite(Image.frombytes("RGBA", (cw, ch), bytes(cb)), cfg["tile_clock"])
                how += ", the game's clock on it"
        elif "L_TRK_" in name:
            rep_png = art_dir(cfg) / cfg.get("logo_png", f"replacements/L_TRK_{t}.png")
            if rep_png.is_file():
                logo = Image.open(rep_png).convert("RGBA")
                how = "the player's logo (replacements)"
            elif cfg.get("logo_box"):
                logo = picture_logo(src.read(loading_xpr(cfg)),
                                    cfg["logo_box"])
                how = "FM1's logo keyed out of its loading picture"
            else:
                logo = None
                img = logo_image(cfg.get("logo_text", "TOKYO\nCIRCUIT"), f.width, f.height)
                how = "text logo (placeholder)"
            if logo is not None:
                img = place_logo(logo, f.width, f.height)
        else:
            pic = xpr_picture(src.read(loading_xpr(cfg)))
            pim = Image.fromarray(np.ascontiguousarray(pic), "RGBA").convert("RGBA")
            how = "FM1's loading picture"
            rep_png = art_dir(cfg) / cfg.get("logo_png", f"replacements/L_TRK_{t}.png")
            pic_png = art_dir(cfg) / cfg.get("picture_png", f"replacements/{t}1.png")
            if pic_png.is_file():
                # the player's picture: as FM4's own track pictures, no logo on it
                pim = Image.open(pic_png).convert("RGBA")
                how = "the player's picture"
            elif cfg.get("logo_box") and rep_png.is_file():
                # the picture carries FM1's own logo in logo_box (the one the player's was keyed
                # from and edited); the loading screen showed it small as "the older one, without
                # the black circle around 'circuit'": the player's logo laid over it, box for box
                x0, y0, x1, y1 = cfg["logo_box"]
                lg = Image.open(rep_png).convert("RGBA")
                if lg.size != (x1 - x0, y1 - y0):
                    lg = lg.resize((x1 - x0, y1 - y0), Image.LANCZOS)
                pim.alpha_composite(lg, (x0, y0))
                how = "FM1's loading picture with the player's logo over FM1's"
            img = fm3env._fit(pim, f.width, f.height, cover=True)
        main[f"media/UI/Textures/{folder}/{name}.xds"] = fm3env._encode_xds(template, img)
        for n in range(2, ribbons + 1) if "RIB_" in name else ():
            # (a point-to-point route) the stage's ribbon number too: the same map, of the race's span (build)
            main[f"media/UI/Textures/{folder}/{pat.format(t=t, n=n)}.xds"] = main[f"media/UI/Textures/{folder}/{name}.xds"]
        if short == "Mini_Track_Ribbons" and cfg.get("tile_icons"):
            # cfg tile_icons {ribbon: (icon, (x, y))}: that layout's track-select tile alone shows a time-of-day icon
            # in its map's picture (<map><ribbon + 1>), made from the game's own tile clock
            import tod_icons
            cw, ch, cb = xdsmod.Xds(tz.read(tidx["ui4/common/clock.xds"])).decode_rgba()
            clock = Image.frombytes("RGBA", (cw, ch), bytes(cb))
            for r, (icon, at) in sorted(cfg["tile_icons"].items()):
                if not 0 <= r < ribbons:
                    raise ValueError(f"tile_icons: ribbon {r} is not one of this track's 0-{ribbons - 1}")
                tile = img.convert("RGBA")
                tile.alpha_composite(tod_icons.ICONS[icon](clock), tuple(at))
                main[f"media/UI/Textures/{folder}/{pat.format(t=t, n=r + 1)}.xds"] = fm3env._encode_xds(template, tile)
            how += f", a time-of-day icon on {len(cfg['tile_icons'])} of them"
        if cfg.get("tod_index") and short == "Track_Images":
            # the loading screen asks for the picture by the time of day's number + 1 (Suzuka1, Suzuka2)
            main[f"media/UI/Textures/{folder}/{t}{cfg['tod_index'] + 1}.xds"] = main[f"media/UI/Textures/{folder}/{name}.xds"]
        made[how] += 1
    log(rep, f"UI art: {dict(made)}")
    borrowed.append("UI art: the track picture is FM1's loading picture, the logo keyed out of it (or the player's own)")


# -- build ---------------------------------------------------------------------------------------------------------
def donor_archive_files(cfg, donor, shaders, tmpl):
    """{name: bytes} the render archive takes from the donor: the kept models (cone, sun, flare, sky dome) under this
    environment's name, their textures, the compiled effects the .pvs names, the resident texture container."""
    env = cfg["env"]
    out = OrderedDict()
    for m in range(DONOR_MODELS):
        if donor.has(donor.obj_name(m)):
            out[f"{env}out.{m:05d}.rmb.bin"] = donor.obj(m)
    ids = set()
    for m in range(DONOR_MODELS):
        ids |= {donor.pvs.slots[k][0] for k in donor.pvs.models[m][0]}
    for key, t in TEMPLATES.items():
        if t["donor"] == donor.env and template_wanted(key, cfg):
            ids |= {donor.pvs.slots[k][0] for k in template_donor_slots(t, donor.pvs.models[t["model"]][0])}
    for tid in sorted(ids):
        out.update(donor.texture_files(tid))
    for s in shaders:
        name = s.decode("latin-1").split("\\")[-1].lower() + ".fxobj"
        for d in [donor] + [t.source for t in tmpl.values() if t.source is not donor]:
            hit = next((i for n, i in d.names.items() if n.endswith("/" + name)), None)
            if hit is not None:
                out[hit.filename] = d.zip.read(hit, check=False)
                break
        else:
            raise SystemExit(f"the donor has no compiled effect {name}")
    out[f"{env}.stx.bin"] = donor.read(f"{donor.env}.stx.bin")
    return out


def used_ids(skip=None):
    """{(kind, value): owner} of the ids the other track ports take: fm3env.py's environments, fm3cut.py's scenery
    packs, fm3track.py's layouts and environment names, and this file's other environments."""
    import fm3env
    import fm3cut
    out = {}
    for k, c in fm3env.ENVS.items():
        for kind in ("package", "offer", "env_id", "etod_id"):
            if c.get(kind) is not None:
                out[(kind, c[kind])] = f"fm3env {k}"
        for t in c.get("tracks", {}):
            out[("track_id", t)] = f"fm3env {k}"
    for k, c in fm3cut.ENVS.items():
        out[("package", c["package"])] = f"fm3cut {k}"
        out[("offer", c["offer"])] = f"fm3cut {k}"
    for k, c in fm3track.TRACKS.items():
        out[("track_id", c["id"])] = f"fm3track {k}"
        for kind in ("package", "offer"):
            if c.get(kind):
                out[(kind, c[kind])] = f"fm3track {k}"
    for k, c in ENVS.items():
        if k != skip:
            for kind, v in cfg_ids(c):
                out[(kind, v)] = f"fm1env {k}"
    return out


def cfg_ids(c):
    """[(kind, value)] of the ids an ENVS entry takes: its package, offer, environment, time of day and track, and a
    point-to-point route's stage track (cfg "open_line")."""
    out = [(kind, c[kind]) for kind in ("package", "offer", "env_id", "etod_id", "track_id")]
    if c.get("open_line"):
        out.append(("track_id", c["open_line"]["stage_track_id"]))
    if c.get("look2"):
        out += [("track_id", c["look2"]["track_id"]), ("track_id", c["look2"]["stage_track_id"])]
    return out


def time_of_day_labels(cfg, rep):
    """The host's loading-screen label sidecar (fm4\\src\\game\\time_of_day_labels.cpp), a loose file beside the pack's
    zips: per layout of cfg "time_of_day_labels" ({track id: string name}) the EnvironmentTimeOfDay.str string its
    pre-race loading screen shows as the conditions, in place of its time-of-day row's Description (FM4 picks the row by
    the environment and the time-of-day index alone, so every layout of an environment with one time of day shows the
    same one). The string is FM4's own or one the port adds (fm3track.ENV_PORTS "table_strings"; a name not of the form
    IDS_Description_<n> cannot meet a later port's row). A layout not listed keeps its row's."""
    labels = cfg["time_of_day_labels"]
    ids = {v for kind, v in cfg_ids(cfg) if kind == "track_id"}
    if set(labels) - ids:
        raise SystemExit(f"time_of_day_labels: tracks {sorted(set(labels) - ids)} are not this environment's")
    bad = [n for n in labels.values() if not re.fullmatch(r"[A-Za-z0-9_]+", n)]
    if bad:
        raise SystemExit(f"time_of_day_labels: {bad} are not string names")
    lines = ['<?xml version="1.0" ?>', "<TimeOfDayLabels>"]
    lines += [f'  <Track Id="{tid}" Description="{name}"/>' for tid, name in sorted(labels.items())]
    lines.append("</TimeOfDayLabels>")
    log(rep, "TimeOfDayLabels.xml: " + "; ".join(f"{t} {n}" for t, n in sorted(labels.items())))
    return ("\r\n".join(lines) + "\r\n").encode("ascii")


def check_ids(key):
    """Stop when an id of ENVS[key] is another port's (the first Tokyo builds took Montserrat's package and offer)."""
    cfg = ENVS[key]
    taken = used_ids(skip=key)
    hits = [f"{kind} {v} is {taken[(kind, v)]}'s" for kind, v in cfg_ids(cfg) if (kind, v) in taken]
    ids = cfg_ids(cfg)
    if len(set(ids)) != len(ids):
        hits.append("the entry takes one id twice")
    if hits:
        raise SystemExit(f"{key}: " + "; ".join(hits))


def build(args):
    import xds
    xds.use_native()       # the C of the track importers, when the library is there; the same bytes
    check_ids(args.env)
    cfg = ENVS[args.env]
    for kv in getattr(args, "cfg", None) or []:
        # --cfg KEY=JSON (iteration on a look: road_shade_fade, road_sun_lift ...): a cfg value for this build only. The memo keys hold
        # cfg only where a cached step reads it through a module value (_ROAD_FADE, _ROAD_LIFT, the sun); for others add --no-cache
        k, _, v = kv.partition("=")
        cfg = dict(cfg, **{k: json.loads(v)})
        print(f"cfg {k} = {cfg[k]!r} (--cfg)")
    if getattr(args, "no_sharp_signs", False):
        # FM1's own signs, the player's art (cfg "texture_art") kept. A full build: the memo keys do not hold cfg
        cfg = dict(cfg, sharp_signs=False)
        args.no_cache = True
    if getattr(args, "no_logo_boards", False):
        # FM1's own four boards, as a build makes them when no board's FM4 sources match (logo_boards). A full build, as above
        cfg = dict(cfg, texture_art={k: v for k, v in cfg["texture_art"].items() if k not in LOGO_BOARDS})
        args.no_cache = True
    if getattr(args, "art_patches", False):
        args.no_cache = True
    global _PROGRESS, SHARP_DIR
    _PROGRESS = {"on": getattr(args, "progress", False), "stop": getattr(args, "stop_file", None)}
    global _JOBS
    _JOBS = getattr(args, "jobs", None)
    if getattr(args, "sharp_dir", None):
        SHARP_DIR = Path(args.sharp_dir)
    _progress(0.0, "start")
    env = cfg["env"]
    out_root = Path(args.out) / args.env
    pack_root = out_root / "pack"
    pkg = pack_root / cfg["package"]
    if pkg.exists():
        shutil.rmtree(pkg)
    stage = Path(args.stage) if args.stage else out_root / "stage"
    stage.mkdir(parents=True, exist_ok=True)
    global CACHE_DIR
    _TC_MEM.clear()
    _DEPS_MEM.clear()
    if getattr(args, "no_cache", False):
        CACHE_DIR = None
        for f in stage.glob("*_slot_means.json"):
            f.unlink()
    else:
        CACHE_DIR = Path(args.cache) if getattr(args, "cache", None) else out_root / "cache"
        CACHE_DIR.mkdir(parents=True, exist_ok=True)
    rep, borrowed = [], []
    src = Fm1Source(args.source or FM1_ISO)
    log(rep, f"== {args.env}: FM1 {cfg['fm1']} from {src.src} -> environment {env} (id {cfg['env_id']}), track "
             f"{cfg['track_id']}, offer {cfg['offer']}, package {cfg['package']}")
    _BOARD_SIGNS.update(dir=None, man={})
    if getattr(args, "art_patches", False):
        SHARP_DIR = ensure_art(cfg, src, stage / "signs", rep)
    elif any(b in cfg["texture_art"] for b in LOGO_BOARDS):
        # the dev tree has the sign set; the boards are made as on a player's PC
        boards = stage / "boards"
        man = {}
        logo_boards(cfg, src, f1.Archive("QuickPreview1.xb2", src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.xb2")), boards, man, rep)
        _BOARD_SIGNS.update(dir=boards, man=man)
    donor = Donor(cfg["donor"], cfg["donor_ribbon"])
    donor_media = donor.media
    main, loose = OrderedDict(), OrderedDict()
    _progress(0.05, "ai")
    # AI first: the line the visibility, grid and cameras follow
    ai, line = convert_ai(cfg, src, rep)
    for rel, data in ai.items():
        loose[f"AI/Tracks/{rel}"] = data
    geo = read_mlp(ai[f"{env}_00.geo"])
    ai_pts = list(zip(geo["fWaypointX"], geo["fWaypointY"], geo["fWaypointZ"]))
    seg = read_mlp(ai[f"{env}_00.seg"])
    # a point-to-point route (cfg "open_line"): the scene is built from FM1's own waypoints; the game's files (visibility,
    # light probes, cameras, database) follow the closed line
    n_real = line["n_real"] if line else len(ai_pts)
    route = route_stage(cfg, src, ai_pts, n_real, rep) if line else None
    # render objects, textures, visibility
    proof = None
    if args.proof:
        proof = set(PROOF_MESHES)
        log(rep, f"PROOF build: only FM1 meshes {sorted(proof)}")
    global _AI_PTS
    _AI_PTS = ai_pts if line is None else ai_pts[:n_real]
    ents, objects, tex, tmpl, skipped, ai_xy, people = build_scene(cfg, src, donor, stage, rep, proof)
    if line is not None:
        ai_xy = np.array([(p[0], p[1]) for p in ai_pts])
    _progress(0.978, "visibility")
    test = [t for t in os.environ.get("FM1ENV_TEST", "").split(",") if t]
    cap = next((int(t[4:]) for t in test if t.startswith("cap=")), MAX_SECTION_MODELS)
    slots = next((int(t[6:]) for t in test if t.startswith("slots=")), MAX_SECTION_SLOTS)
    fm1_cells = None
    if cfg.get("fm1_vis") and proof is None:
        import fm1pvs
        fm1_cells = fm1pvs.Pvs(src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.pvs")).cell_sets("mesh")
    # the looks (cfg "lightmaps", "look2"): each its lightmaps and sky, a .pvs of its own over the same objects
    lks = looks(cfg)
    lk_maps = {}
    if len(lks) > 1 or lks[0]["lightmaps"]:
        _progress(0.97, "looks")
        for lk in lks:
            c = lk["cfg"]
            if lk["look"] and c.get("sky") and SKY_MODEL < len(donor.pvs.models):
                img = fm1_sky_image(c, src) if c["sky"].get("fm1") else sky_image(c, donor)
                tex.sky(img, donor.pvs.models[SKY_MODEL][0][0], key=("sky", lk["look"]),
                        dither=bool(c["sky"].get("dxt_dither")))
            sx, sy, sz = sun_vector(c) if c.get("sun") else (0.0, 1.0, 0.0)
            lk_maps[lk["look"]] = look_lightmaps(lk, tex, rep, sun=(sx, sy, -sz))
        for info in tex.by_key.values():
            ents.update(info["files"])
    pvs, shaders = build_pvs(cfg, donor, objects, tex, tmpl, ai_xy, rep, max_models=cap, max_slots=slots,
                             fm1_cells=fm1_cells, n_real=line["n_real"] if line else None, lm_map=lk_maps.get(0))
    pvs_of = {0: pvs}
    for lk in lks[1:]:
        pvs_of[lk["base"]], _sh = build_pvs(lk["cfg"], donor, objects, tex, tmpl, ai_xy, rep, max_models=cap,
                                            max_slots=slots, fm1_cells=fm1_cells, n_real=line["n_real"] if line else None,
                                            lm_map=lk_maps.get(lk["look"]), sky_key=("sky", lk["look"]))
    ents.update(donor_archive_files(cfg, donor, shaders, tmpl))
    borrowed.append(f"render archive: FM4 {cfg['donor']}'s compiled effects, sky dome, sun, cone and resident texture "
                    f"container ({cfg['donor']}.stx.bin; FM1's textures draw a donor texture of about their colour until "
                    f"streamed)")
    arc_name = f"{env}_pri_65.zip"
    arc = stage / arc_name
    _progress(0.985, "archive")
    write_zip(arc, sorted(ents.items(), key=lambda e: e[0].lower()), method=TRACK_ZIP_METHOD)
    check_layout(arc)
    log(rep, f"render archive: {arc_name} {arc.stat().st_size:,} bytes, {len(ents)} entries")
    # environment files
    main[f"media/Tracks/{env}/TrackSettings.xml"] = track_settings(cfg, donor_media, rep, borrowed)
    tod = cfg["donor_tod"]
    cube = look_cube(cfg, donor_media) if cfg.get("cube_from") else \
        ci(donor_media, f"staticcarcubemap{tod}.xpr" if tod else "staticCarCubemap.xpr")
    main[f"media/Tracks/{env}/staticcarcubemap.xpr"] = cube.read_bytes()
    if cfg.get("tod_index"):
        # the files FM4 asks for at that time of day
        main[f"media/Tracks/{env}/TrackSettings{cfg['tod_index']}.xml"] = main[f"media/Tracks/{env}/TrackSettings.xml"]
        main[f"media/Tracks/{env}/staticcarcubemap{cfg['tod_index']}.xpr"] = main[f"media/Tracks/{env}/staticcarcubemap.xpr"]
    borrowed.append(f"staticcarcubemap.xpr = FM4 {cfg['donor']}'s {cube.name} (Sunset)")
    smoke = ci(donor_media, "smoke.dds")
    if smoke.is_file():
        main[f"media/Tracks/{env}/smoke.dds"] = smoke.read_bytes()
    main[f"media/Tracks/{env}/{env}_ribbon00.sh"] = probes(cfg, donor_media, ai_pts, rep, borrowed,
                                                           roofed_waypoints(cfg, src, ai_pts))
    rdir = "Ribbon_00"
    main[f"media/Tracks/{env}/{rdir}/{env.lower()}_00.pvs"] = pvs
    dcrowd = ci(donor_media, f"Ribbon_{cfg['donor_ribbon']:02d}", f"{cfg['donor'].lower()}_track_{cfg['donor_ribbon']:02d}.crowd")
    main[f"media/Tracks/{env}/{rdir}/{env.lower()}_track_00.crowd"] = crowd_file(people, ai_xy, dcrowd.read_bytes(), rep)
    main[f"media/Tracks/{env}/{rdir}/CollObjs.xml"] = b'<?xml version="1.0" ?>\r\n<CollObjs>\r\n</CollObjs>\r\n'
    # a point-to-point route with cfg open_line "floor": collision under the whole closed line (open_line_col)
    floor = line is not None and bool(cfg["open_line"].get("floor"))
    col_line = None if not floor else {
        "pts": np.c_[geo["fWaypointX"], geo["fWaypointY"], geo["fWaypointZ"]],
        "lat": np.c_[geo["fNormalX"], geo["fNormalY"]], "chi": np.c_[geo["fLeftWallChi"], geo["fRightWallChi"]]}
    # cfg "edge_no_penalty": the road past the line's edge out to the walls on FM4's no-penalty surfaces (FM1's own
    # waypoints; edge_no_penalty)
    edges = None if not cfg.get("edge_no_penalty") else {
        "pts": np.c_[geo["fWaypointX"], geo["fWaypointY"], geo["fWaypointZ"]],
        "lat": np.c_[geo["fNormalX"], geo["fNormalY"]], "chi": np.c_[geo["fLeftWallChi"], geo["fRightWallChi"]],
        "n": n_real}
    loose[f"Tracks/{env}/{rdir}/{env.lower()}_track_00.col"] = convert_col(
        src.read(f"media/Tracks/{cfg['fm1']}/QuickPreview1.col"), rep, col_line, edges)
    if line is not None:
        a = line_audit(loose[f"Tracks/{env}/{rdir}/{env.lower()}_track_00.col"], geo, line["n_real"])
        log(rep, "collision audit: " + a["text"] + ("" if floor else " (for information: no floor, cfg open_line "
                                                                     "\"floor\" off; not a problem)"))
    st = Counter()
    seg3 = fm1_cams_to_fm3(src.mega_file(f"tracks\\{cfg['fm1'].lower()}\\tracksegcams.xml").decode("latin-1"),
                           route["frac"] if route else None)
    # the pre-race vista is picked from the cuts as converted, before the finish cut replaces the last ones
    segcams_fm1 = fm3track.convert_cams(seg3, Counter())
    if route and cfg["open_line"].get("finish_cam"):
        seg3 = finish_cam(seg3, cfg["open_line"]["finish_cam"], route, ai_pts, rep)
    segcams = fm3track.convert_cams(seg3, st)
    main[f"media/Tracks/{env}/{rdir}/TrackSegCams.xml"] = segcams.encode("latin-1")
    main[f"media/Tracks/{env}/{rdir}/PreRaceCams.xml"] = prerace_cams(
        cfg, segcams_fm1, donor_media, ai_pts, rep, borrowed, route["start_s"] if route else 0.0).encode("latin-1")
    if route:
        # the stage's ribbon: its cameras (base-lap cut times, as Fujimi Kaido's stages) and an empty CollObjs; its
        # visibility, collision and light probes are the base ribbon's (its ReverseIndex)
        for name in ("TrackSegCams.xml", "PreRaceCams.xml", "CollObjs.xml"):
            main[f"media/Tracks/{env}/Ribbon_01/{name}"] = main[f"media/Tracks/{env}/{rdir}/{name}"]
    log(rep, f"cameras: FM1's TrackSegCams ({st['converted']} cuts) in FM4's Version 3; pre-race in FM4's rhythm"
             + ("; the stage's ribbon the same" if route else ""))
    ribbons_all = sorted({r for lk in lks for r in (lk["base"], lk["stage"]) if r is not None})
    if len(lks) > 1:
        # per ribbon: the look's TrackSettings and car cube (the loader tries Ribbon_NN\TrackSettings.xml first; Crown
        # Jewel ships Ribbon_NN\staticcarcubemap.xpr); a second look's base ribbon: its .pvs, probes, collision, crowd,
        # and every ribbon its cameras
        for lk in lks:
            c = lk["cfg"]
            ts = track_settings(c, donor_media, rep, borrowed)
            cb = look_cube(c, donor_media)
            for r in (lk["base"], lk["stage"]):
                if r is not None:
                    main[f"media/Tracks/{env}/Ribbon_{r:02d}/TrackSettings.xml"] = ts
                    main[f"media/Tracks/{env}/Ribbon_{r:02d}/staticcarcubemap.xpr"] = cube_stops(cb.read_bytes(), c.get("cube_stops"))
            if not lk["look"]:
                continue
            b = lk["base"]
            main[f"media/Tracks/{env}/Ribbon_{b:02d}/{env.lower()}_{b:02d}.pvs"] = pvs_of[b]
            main[f"media/Tracks/{env}/Ribbon_{b:02d}/{env.lower()}_track_{b:02d}.crowd"] = \
                main[f"media/Tracks/{env}/{rdir}/{env.lower()}_track_00.crowd"]
            loose[f"Tracks/{env}/Ribbon_{b:02d}/{env.lower()}_track_{b:02d}.col"] = loose[f"Tracks/{env}/{rdir}/{env.lower()}_track_00.col"]
            main[f"media/Tracks/{env}/{env}_ribbon{b:02d}.sh"] = probes(c, donor_media, ai_pts, rep, borrowed,
                                                                        roofed_waypoints(c, src, ai_pts))
            for r in (b, lk["stage"]):
                if r is not None:
                    for name in ("TrackSegCams.xml", "PreRaceCams.xml", "CollObjs.xml"):
                        main[f"media/Tracks/{env}/Ribbon_{r:02d}/{name}"] = main[f"media/Tracks/{env}/{rdir}/{name}"]
        log(rep, f"looks: {len(lks)}; ribbons {ribbons_all}, each with its look's TrackSettings and car cube")
    loose.update(audio_files(cfg, rep, borrowed, ribbons=tuple(ribbons_all) if route or len(lks) > 1 else (0,)))
    # the loose files the development folder's modules add for a track whose cfg asks for them (_LOOSE_HOOKS)
    for hook in _LOOSE_HOOKS:
        loose.update(hook(cfg, src, rep, sys.modules[__name__]))
    if cfg.get("time_of_day_labels"):
        loose[f"Tracks/{env}/TimeOfDayLabels.xml"] = time_of_day_labels(cfg, rep)
    _progress(0.993, "menus")
    ui_art(cfg, src, ai_pts if route is None else ai_pts[route["start_wp"]:route["finish_wp"] + 1], main, rep, borrowed,
           ribbons=max(ribbons_all) + 1 if route else 1)
    # database
    tabs = db_rows(cfg, src, ai_pts, seg, rep, borrowed, route)
    for lk in lks[1:]:
        look_rows(cfg, tabs, lk, rep)
    patch = stage / f"{cfg['offer'] * 1000}_merge.slt"
    fm3track.write_patch(tabs, patch)
    main[f"media/db/patch/{patch.name}"] = patch.read_bytes()
    loose.update(fm3track.event_races_loose(cfg["offer"], rep))   # the career Event List's races
    # package (the Launch Track Pack's layout)
    dzd = pkg / "Media" / "DLCZips"
    dzd.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{cfg['offer']}.puboffer").write_bytes(b" \r\n")
    # the menu pictures in a zip of their own at priority 70 (fm3track.write_offer_zips)
    main_zip, ui_zip, n_main, n_ui = fm3track.write_offer_zips(dzd, cfg["offer"], main, TRACK_ZIP_METHOD)
    lroot = dzd / f"{cfg['offer']}_pri_65" / "Media"
    for rel, data in loose.items():
        p = lroot / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    shutil.copyfile(arc, dzd / arc_name)
    lines = ['<?xml version="1.0" ?>', "<zipmount>",
             f'   <zip Name="{arc_name}" Mount="game:\\Media\\Tracks\\{env}\\bin\\" '
             f'AltRootPath="game:\\Media\\Tracks\\{env}\\bin\\" ShouldCache="0" />',
             "</zipmount>"]
    (dzd / "zipmount.xml").write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
    (pack_root / f"{cfg['package']}.header").write_bytes(fm3track.content_header(cfg["package"], cfg["display"], 1))
    size = sum(f.stat().st_size for f in pkg.rglob("*") if f.is_file())
    log(rep, f"package: {main_zip.name} {main_zip.stat().st_size:,} bytes ({n_main} entries), "
             + (f"{ui_zip.name} {ui_zip.stat().st_size:,} bytes ({n_ui} menu pictures), " if ui_zip else "")
             + f"loose {len(loose)} files, {arc_name} {arc.stat().st_size:,} bytes; {size / 2 ** 20:.1f} MB in all")
    log(rep, "BORROWED from FM4 (stand-ins):")
    for b in borrowed:
        log(rep, f"  - {b}")
    zip_check(cfg, pkg, rep)
    (out_root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    (out_root / "borrowed.json").write_text(json.dumps(borrowed, indent=1), encoding="utf-8")
    print(f"pack: {pkg}")
    _progress(1.0, "done")
    return 0


# The proof build's meshes (FM1 record numbers in Tokyo's pack): a road piece, a building, an alpha-tested bush
PROOF_MESHES = [3743, 3744, 2312, 13]        # road_01 / road_02 under the grid, s4_r11 (a 32 m block), bushes20


def check(args):
    """Offline: every render object parses (track_mesh, materials, pass slots), the .pvs parses and every model's
    file is in the archive, the .col reads back, the AI files read."""
    cfg = ENVS[args.env]
    env = cfg["env"]
    pkg = Path(args.out) / args.env / "pack" / cfg["package"]
    dz = pkg / "Media" / "DLCZips"
    arc = FZip(dz / f"{env}_pri_65.zip")
    names = {i.filename.lower(): i for i in arc.infos()}
    main = FZip(dz / f"{cfg['offer']}_pri_65.zip")
    pvs = PvsFile(main.read(f"media/Tracks/{env}/Ribbon_00/{env.lower()}_00.pvs"))
    bad = 0
    for m in range(len(pvs.models)):
        n = f"{env.lower()}out.{m:05d}.rmb.bin"
        if n not in names:
            if pvs.models[m][1]:
                bad += 1
                print("missing", n)
            continue
        d = arc.read(names[n], check=False)
        try:
            P = tm.parse(d)
            mats, _sh, _e = rc.materials(d)
            rc.split_post(d)
            for p in P:
                for s in p["subs"]:
                    if max(s["idx"]) != 0xFFFF and max(s["idx"]) >= p["count"]:
                        raise ValueError("index out of range")
                    if any(i >= p["count"] and i != 0xFFFF for i in s["idx"]):
                        raise ValueError("index out of range")
        except Exception as e:
            bad += 1
            print(n, "BAD", e)
    for s in pvs.slots:
        if s[6] in (4, 12) and f"_0x{s[0]:08x}.bix" not in names:
            print("slot without file", hex(s[0]))
            bad += 1
    col = (dz / f"{cfg['offer']}_pri_65" / "Media" / "Tracks" / env / "Ribbon_00" / f"{env.lower()}_track_00.col").read_bytes()
    if cfg.get("open_line"):
        # a point-to-point route with cfg open_line "floor": ground under the whole closed line, nothing across it, no
        # tight turn on the closing path (without the floor the audit is shown, not counted: FM1's road ends at its walls)
        lm = dz / f"{cfg['offer']}_pri_65" / "Media"
        geo = read_mlp((lm / "AI" / "Tracks" / f"{env}_00.geo").read_bytes())
        n_real = read_mlp((lm / "AI" / "Tracks" / f"{env}_00.seg").read_bytes())["iStart"][-1] + 1
        a = line_audit(col, geo, n_real)
        floor = bool(cfg["open_line"].get("floor"))
        print(f"the closed line on the collision: {a['text']}"
              + ("" if floor else " (for information: no floor, cfg open_line \"floor\" off; not counted)"))
        bad += a["problems"] if floor else 0
        for lk in looks(cfg)[1:]:
            b = lk["base"]
            if (lm / "Tracks" / env / f"Ribbon_{b:02d}" / f"{env.lower()}_track_{b:02d}.col").read_bytes() != col:
                print(f"  Ribbon_{b:02d}'s collision is not Ribbon_00's")
                bad += 1
    # the database patch merged into FM4's: the loader query, the Free Play layout list, the aux rows
    import xml.etree.ElementTree as ET
    patches = [(Path(i.filename).name, main.read(i)) for i in main.infos(["media/db/patch/*"])]
    db = fm3track.merged(patches)
    tid = cfg["track_id"]
    r = db.execute("SELECT Tracks.*, Environments.MediaName FROM Tracks INNER JOIN Environments ON "
                   "Tracks.EnvironmentId=Environments.Id WHERE Tracks.id=?", (tid,)).fetchall()
    lay = db.execute("SELECT id FROM Tracks WHERE EnvironmentId=? AND Active=1 AND RibbonConfiguration<>4",
                     (cfg["env_id"],)).fetchall()
    print(f"loader query for {tid}: {len(r)} row; Free Play layouts of {cfg['env_id']}: {[x[0] for x in lay]}")
    bad += len(r) != 1
    for tb, key, colname in fm3track.AUX_TABLES:
        t = rows(db, "SELECT * FROM Tracks WHERE id=?", (tid,))[0]
        kv = t[colname] if colname else tid
        c = db.execute(f"SELECT COUNT(*) FROM [{tb}] WHERE [{key}]=?", (kv,)).fetchone()[0]
        print(f"  {tb} {key}={kv}: {c}")
    have = fm3track.pack_files(pkg)
    ai = f"{env}_00"
    need = [f"media/tracks/{env}/ribbon_00/{n}" for n in ("preracecams.xml", "tracksegcams.xml", "collobjs.xml",
                                                          f"{env}_00.pvs", f"{env}_track_00.crowd")]
    need += [f"tracks/{env}/ribbon_00/{env}_track_00.col", f"media/tracks/{env}/{env}_ribbon00.sh",
             f"media/tracks/{env}/tracksettings.xml", f"media/tracks/{env}/staticcarcubemap.xpr"]
    need += [f"ai/tracks/{ai}{e}" for e in (".geo", ".seg", ".irt")] + [f"ai/tracks/level{n}/{ai}.bin" for n in (1, 2, 3)]
    need += [f"ai/tracks/segmentprofiles/{ai}/default.bin"]
    need += [f"audio/tracks/{env}/ribbon_00/{env}ribbon_00{s}.xml" for s in ("", "reverb", "decisionzones")]
    for p in need:
        p = p.lower()
        hit = p in have or f"media/{p}" in have
        if not hit:
            print("  MISSING", p)
            bad += 1
    for i in main.infos(["*cams.xml"]):
        root = ET.fromstring(main.read(i))
        vers = Counter(c.get("Version") for c in root)
        print(f"  {i.filename}: {len(root)} cameras, versions {dict(vers)}")
        bad += set(vers) != {"3"} or int(root.get("NumCams")) != len(root)
    print(f"{len(pvs.models)} models, {len(pvs.instances)} instances, {len(pvs.sections)} sections, {len(pvs.slots)} slots; "
          f"collision {len(read_col4(col))} triangles; problems {bad}")
    return 1 if bad else 0


def install(args, remove=False):
    cfg = ENVS[args.env]
    fm3track.guard(args.root, args.allow_player_profile)
    import fm3env
    pkg = fm3env.long_path(Path(args.out) / args.env / "pack" / cfg["package"])
    dst, hdr = fm3track.content_paths(fm3env.long_path(args.root), cfg["package"])
    check_ids(args.env)
    # never replace another pack that sits under this package id: only a folder holding this environment's own
    # render archive (or none) is removed
    own = dst / "Media" / "DLCZips" / f"{cfg['env']}_pri_65.zip"
    if dst.exists() and any(dst.iterdir()) and not own.exists():
        raise SystemExit(f"{dst} holds another pack (no {own.name}): not replaced")
    if remove:
        if dst.exists():
            shutil.rmtree(dst)
        if hdr.exists():
            hdr.unlink()
        print(f"removed {dst} and {hdr}")
        return 0
    from pack_install import replace_package
    replace_package(pkg, dst)  # the installed one stays until the new copy is complete
    hdr.parent.mkdir(parents=True, exist_ok=True)
    hdr.write_bytes((pkg.parent / f"{cfg['package']}.header").read_bytes())
    print(f"installed {cfg['package']} -> {dst}\n  header -> {hdr}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("--source", help="the FM1 disc image (.iso) or a folder holding media\\...")
    p.add_argument("--out", default=str(OUT))
    p.add_argument("--stage", help="where the render archive is written first (large)")
    p.add_argument("--proof", action="store_true", help="only the proof meshes (PROOF_MESHES)")
    p.add_argument("--cache", help="the build cache folder (default: <out>\\<env>\\cache)")
    p.add_argument("--no-cache", "--full", dest="no_cache", action="store_true",
                   help="a full build: no build cache read or written")
    p.add_argument("--no-sharp-signs", dest="no_sharp_signs", action="store_true",
                   help="leave out the upscaled signs (cfg sharp_signs); the player's art stays; always a full build")
    p.add_argument("--sharp-dir", help="the sign pictures' folder (default SHARP_DIR)")
    p.add_argument("--art-patches", action="store_true",
                   help="the art and sign pictures from <art>\\patches over the source's textures (FM4ever Setup); a full build")
    p.add_argument("--no-logo-boards", action="store_true",
                   help="FM1's own four boards in place of the ones with FM4 / Xbox 360 logos (LOGO_BOARDS); a full build")
    p.add_argument("--progress", action="store_true", help="@progress lines for FM4ever Setup")
    p.add_argument("--jobs", type=int, help="worker processes for the parallel steps (default: scripts\\data\\jobcount.py)")
    p.add_argument("--stop-file", help="stop (exit 2) when this file appears")
    p.add_argument("--cfg", action="append", metavar="KEY=JSON",
                   help="a track cfg value for this build only (a look's iteration, e.g. road_shade_fade=0.25)")
    p = sub.add_parser("stage-art")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("--source", help="the FM1 disc image (.iso) or a folder holding media\\...")
    p.add_argument("--sharp-dir", help="the sign pictures' folder (default SHARP_DIR)")
    p = sub.add_parser("manifest")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("--source", help="the FM1 disc image (.iso) or a folder holding media\\...")
    p = sub.add_parser("check")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("--out", default=str(OUT))
    for name in ("install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("env", choices=list(ENVS))
        p.add_argument("root")
        p.add_argument("--out", default=str(OUT))
        p.add_argument("--allow-player-profile", action="store_true")
    a = ap.parse_args()
    if a.cmd == "build":
        # the C builder only: no library, no build, never the slow Python by accident
        try:
            import track_native
            track_native.require()
        except (ImportError, RuntimeError) as e:
            print(f"fm1env build: {e}", file=sys.stderr)
            return 3
        return build(a)
    if a.cmd == "stage-art":
        return stage_art(a)
    if a.cmd == "manifest":
        return write_manifest_entries(a)
    if a.cmd == "check":
        return check(a)
    return install(a, remove=(a.cmd == "uninstall"))


if __name__ == "__main__":
    sys.exit(main())

