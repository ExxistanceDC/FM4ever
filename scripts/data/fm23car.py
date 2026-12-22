#!/usr/bin/env python3
"""Cars from the player's own Forza Motorsport (2023, Steam) into Forza Motorsport 4 (proof of concept).

    python fm23car.py allocate [--write]                  car id / offer / package / names of each registry
                                                          car (scripts\\data\\newer_cars.json), checked against
                                                          FM4, every port and the arcade cars
    python fm23car.py build <MediaName> [--fm2023 <install>] [--out data\\mods\\newer] [--fm4-store <store>]
        the car's FM4 files, database rows and content package (installed form):
        <out>\\<MediaName>\\stage\\media\\...  and  <out>\\<MediaName>\\pack\\<package>[.header]
        a car whose registry "game" is "fm7" reads an FM7 `media` folder instead: --fm7 <the folder holding it>
        (fm7src.py: its part files and materials in FM2023's form); "game": "fh5" a Forza Horizon 5 folder: --fh5
        <the folder holding its media folder>; --source fm2023 | fm7 | fh5 builds a registered car from
        another game's zip of the same media name (a candidate build: compare, never install over the car's pack)
    python fm23car.py verify <MediaName> [--out ...]      the built package offline (hzcar.py verify)
    python fm23car.py install <MediaName> <content root> [--allow-player-profile]
    python fm23car.py uninstall <MediaName> <content root> [--allow-player-profile]

Stdlib only.  The FM2023 car zip is read in place from the player's install (read-only; modelbin.py, fzip.py);
the FM4 side is model3car.py's: the donor car's FM4 files as templates, its part names (FM4 draws
only parts it knows by name), carbin.py's writer, the donor's database rows cloned under a new id.

What the proof of concept converts:
  kits             the registry's "kits": FM2023's visual upgrades as FM4 kit parts (bumperFrace, bumperFb, skirtLb /
                   skirtRb, wingb / wingc / wingrace, cagerace; add_kits) and their body-kit rows (fm4upgrades.py);
                   a slot entry with "offer": false (and an "offer_why") is kept in the registry but left out of
                   both the model and the rows, so that slot stays stock only
  upgrades         the registry's "upgrades": FM4's performance upgrade tree over the stock rows (fm4upgrades.py:
                   FM4's level / step / formula rules, an engine template and the donor for per-car values)
  _lod0.carbin     FM2023's stock exterior parts at LOD0 (the plate left out; kit parts as above), each part
                   file mapped onto the donor's part of the same role (bumperf_a -> bumperFa, doors / fenders /
                   body / engine -> body, ...); a floor under the car in `undercarriage` (the drop shadow)
  _cockpit.carbin  the interior at LOD0, the parts FM4 keeps in the cockpit file (hooda, glassF / LF / RF,
                   mirrorL / R, steering_wheel, seats), the outside panels the cockpit eye faces (inset copies)
                   and the cabin shell seen from inside (the outer skin turned round, dark)
  .carbin          LOD1-5 of the same parts, FM2023's own lower LODs
  textures         one 1024 sheet for nodamage / damage / lights / interior (Atlas): flat colour cells (the paint
                   swatch white with alpha 0: FM4 paints there, the car stays repaintable; trims and interior
                   in FM4 library materials over their colour cell) and pictures: the brake rotor's face, the
                   calliper badge, FM2023's interior symbols, labels and side dial faces (bake_decals: cut
                   out on FM4's cockpit `badge`, the dials on `gauge_emissive`); the paint's UV0 on FM2023's
                   livery layout where it is (the masks' texture space: FM4 draws each view's vinyls flat inside
                   its mask), the cells and the outside's pictures beside it, the outside's sheets at 2048, so
                   FM4's vinyls and decals land where they are placed (LIVERY_UVSET)
  analog dials     registry "dash": "analog" with "gauges" (a car with no UI\\ page, an analog dash): FM2023's needle
                   meshes by bone as FM4's <prefix>_min / _mid / _max parts, the cockpit's gauge records and the
                   carattribs ticks (needle_parts, gauge_block, gauge_ticks)
  livery masks     FM2023's, masks.xml as it is (livery_masks)
  damage           FM2023's damage morph (MBuf) as FM4's per-vertex damage words on the damaged parts, every LOD,
                   kits and the cockpit file's copies (damage_word: x DAMAGE_SCALE, FM4's depth); damage_lod0 /
                   damage the clean sheet with FM4's damaged look over the paint (damage_sheet), damagelights the
                   lights sheet darkened as FM4's (damage_lights); parts falling off: the donor's carattribs
                   (mirrors, wing)
  normals          smooth normals from the geometry (crease angle CREASE_DEG), per FM2023 part file and LOD:
                   FM2023's own normal field is not decoded yet
  physics          the donor's database rows cloned with stock parts only, then the registry's "physics" block:
                   the real car's weight, distribution, torque curve (engine + electric as one
                   engine), gearing, tyres and rims, brakes, the wheel positions from FM2023's wheel
                   transforms, ride heights, springs at the real axle loads, anti-roll bar split
                   from the bar sizes, the rear differential from its torque-bias ratios, a stock
                   turbo part as FM4's turbo cars have (stock_turbo), body drag from the real top
                   speed (apply_physics); the wheel an FM4 template rim (19 in front, 20 in rear)
  sound            the registry's sound_donor's engine / car-model audio tuning (FM4 reads <Data_Engine.MediaName>_ET);
                   with "fm2023_sound": {"bank", "use": true} (only once the car's sound is approved) the
                   car's own FM2023 sound instead (fm23sound.py)
  everything else  the donor's: collision (mapped to the NSX's length), car attributes, tuning rows; the make,
                   lamp, steering-wheel and eye positions the NSX's
"""
import argparse
import json
import math
import operator
import os
import re
import shutil
import struct
import sys
from collections import Counter, OrderedDict, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                    # noqa: E402
import fm23rig                                   # noqa: E402
import fm3conv                                   # noqa: E402
import fm7src                                    # noqa: E402
import hzmakes                                   # noqa: E402
import model3car                                 # noqa: E402
import modelbin                                  # noqa: E402
import newer_registry                            # noqa: E402
import xds                                       # noqa: E402

HERE = Path(__file__).resolve().parent
DATA = model3car.DATA
REGISTRY = newer_registry.PUBLIC
# Forza Motorsport (2023)'s install for a run by hand: the FM4_FM2023 environment variable, else none (--fm2023 needed);
# FM4ever Setup always names the folder it found
DEFAULT_FM2023 = Path(os.environ["FM4_FM2023"]) if os.environ.get("FM4_FM2023") else None
CREASE_DEG = 50.0               # faces sharing a corner within this angle are smoothed together
COCKPIT_INSET = 0.0015          # metres the cockpit file's copy of an outside panel lies behind it
SHELL_INSET = 0.003             # metres the cabin shell lies inside the outer skin


class ConvError(Exception):
    pass


# ----------------------------------------------------------------------------------------------
# Part map: FM2023 part file (base name, lower case) -> FM4 part name (the donor's, AUD_R8V10_10) and the
# LOD0 file FM4 keeps it in.  Files not listed are left out (reported).

PARTS = {
    # front
    "bumperf_a": "bumperFa", "bumperfhoneycomb_a": "bumperFa", "trunkbay_a": "bumperFa",
    # rear
    "bumperr_a": "bumperRa", "bumperrbadge_a": "bumperRa", "bumperrhoneycomb_a": "bumperRa",
    "bumperrsidemarkers_a": "bumperRa", "glassbumperrsidemarkers_a": "bumperRa", "exhaust_a": "exhaustLa",
    # the shell: doors, fenders, sills, engine (seen through the engine-cover glass)
    "body_a": "body", "bodyhoneycomb_a": "body", "bodysidemarkers_a": "body", "glassbodysidemarkers_a": "body",
    "doorsill_a": "body", "storage_a": "body", "fenders_a": "body", "doorlf_a": "body", "doorrf_a": "body",
    "doorhandlelf_a": "body", "doorhandlerf_a": "body", "doorjamblf_a": "body", "doorjambrf_a": "body",
    "mirrorbasel_a": "body", "mirrorbaser_a": "body", "engine_a": "body", "enginebay_a": "body",
    "skirtl_a": "skirtLa", "skirtr_a": "skirtRa",
    "trunk_a": "trunk", "trunkliner_a": "trunk", "wing_a": "winga",
    # lamps
    "headlightl_a": "headlightL", "headlightr_a": "headlightR", "glasslhl_a": "glassLHL", "glassrhl_a": "glassRHL",
    "taillightl_a": "taillightL", "taillightlbulbs_a": "taillightL", "taillightr_a": "taillightR",
    "taillightrbulbs_a": "taillightR", "glassltl_a": "glassLTL", "glassrtl_a": "glassRTL",
    "taillightc_a": "trunk", "glassctl_a": "trunk", "glasschmsl_a": "trunk", "taillightchmsl_a": "trunk",
    # glass outside
    "glasslr_a": "glassLR", "glassrr_a": "glassRR", "glassr_a": "glassR",
    # the cockpit file's parts (as the donor keeps them)
    "hood_a": "hooda", "hoodbadge_a": "hooda", "hoodhoneycomb_a": "hooda", "hoodliner_a": "hooda",
    "glassf_a": "glassF", "glassc_a": "glassF", "wipers_a": "glassF", "glassfint_a": "glassF", "glasscint_a": "glassF",
    "glasslf_a": "glassLF", "glasslfint_a": "glassLF", "glassrf_a": "glassRF", "glassrfint_a": "glassRF",
    "wingmirrorl_a": "mirrorL", "wingmirrorr_a": "mirrorR",
    "steeringwheel_a": "steering_wheel", "seatl_a": "seatL", "seatr_a": "seatR",
    # a one-piece body's (its nose and tail in body_a, no bumper files): trims, badges and side markers on the shell,
    # driving lamps in the nose beside the headlamps, the headlamps' bulbs; FM4's own cars of one-piece bodies keep
    # their lamps in `body` too
    "bumperfbadge_a": "body", "bumperfsidemarkers_a": "body", "bodybadge_a": "body", "bodygascap_a": "body",
    "bodytrim_a": "body", "fenderssidemarkers_a": "body", "fendersvent_a": "body",
    "foglightl_a": "headlightL", "foglightlbulbs_a": "headlightL", "glasslfl_a": "glassLHL",
    "foglightr_a": "headlightR", "foglightrbulbs_a": "headlightR", "glassrfl_a": "glassRHL",
    "headlightlbulbs_a": "headlightL", "headlightrbulbs_a": "headlightR", "glassrhl": "glassRHL",
    "trunktrim_a": "trunk", "hoodvent_a": "hooda",
    # the 2015 Cayman GTS's (por_caymangts_15): its black GTS trims (front intake surrounds, the side intakes behind
    # the doors, the rear diffuser - "Custom" files, black plastic on the stock car: offline renders show the
    # intakes open without them), the intake grilles ("Diamond" files), the front side-marker lenses and the rear
    # lettering on the engine lid
    "bumperfcustom_a": "bumperFa", "bumperfdiamond_a": "bumperFa", "glassbumperfsidemarkers_a": "bumperFa",
    "bumperrcustom_a": "bumperRa", "bodycustom_a": "body", "bodydiamond_a": "body", "trunkemblem_a": "trunk",
    # the 2017 Alpine A110's (ren_alpinea110_17): the lower front grille (a part of its own), the chrome badge, filler
    # flap and side-marker lens and bulbs on the fenders, and the small fixed panes at the front of the door glass
    "grille_a": "bumperFa", "fendersbadge_a": "body", "fendersgascap_a": "body", "fenderssidemarkersbulbs_a": "body",
    "glassfenderssidemarkers_a": "body", "glasslfsmall_a": "glassLF", "glassrfsmall_a": "glassRF",
    # the 2021 Mercedes-AMG ONE's (mer_amgone_21): the real car's markings as livery-sticker meshes over the panels
    # (`*Livery_a`, FM2023's livery_002 picture: the star on the nose, the AMG lettering in the lower front grille,
    # "E PERFORMANCE" low on the doors; the fin's carbon strips), the rear diffuser's diamond grille ("Diamond", as the
    # Cayman GTS's), the chrome rear badge and the window behind the cabin
    "hoodlivery_a": "hooda", "bumperflivery_a": "bumperFa", "doorlflivery_a": "body", "doorrflivery_a": "body",
    "bodylivery_a": "body", "bumperrdiamond_a": "bumperRa", "trunkbadge_a": "trunk", "glassm_a": "glassR",
    # the 2023 Lotus Emira's (lot_emira_23): the nose badge, and the third brake lamp (FM2023 spells it "tailight")
    "bumperfemblem_a": "bumperFa", "tailightchmsl_a": "trunk",
    # a mid-engined car's: the honeycomb grilles in the side intakes, the bumpers' side-marker bulbs, the fenders'
    # livery stickers and the doors' script badges (`*Livery_b`, a badge picture), the quarter-lights at the front of
    # the door glass, the glass over the engine and the rear lettering under the wing (on the tail, not the wing part:
    # FM4 hides `winga` with every wing kit)
    "skirtlhoneycomb_a": "skirtLa", "skirtrhoneycomb_a": "skirtRa", "bumperfsidemarkersbulbs_a": "bumperFa",
    "bumperrsidemarkersbulbs_a": "bumperRa", "fenderslivery_a": "body", "doorlflivery_b": "body",
    "doorrflivery_b": "body", "glasslsmall_a": "glassLF", "glassrsmall_a": "glassRF", "glasshood_a": "trunk",
    "wingemblem_a": "trunk",
    # a four-door car's: the rear doors, their jambs and handles on the shell, the rear door glass with the rear side
    # glass (FM4's own four-door cars keep it in glassLR / glassRR; no glassLM / glassRM), the indicator
    # lenses in the mirror housings, the roof aerial and the rear wiper on the tailgate glass
    "doorlr_a": "body", "doorrr_a": "body", "doorjamblr_a": "body", "doorjambrr_a": "body", "doorhandlelr_a": "body",
    "doorhandlerr_a": "body", "glasslm_a": "glassLR", "glassrm_a": "glassRR", "glasswingmirrorsidemarkerl_a": "mirrorL",
    "glasswingmirrorsidemarkerr_a": "mirrorR", "bodyantenna_a": "body", "wiperrear_a": "glassR",
    # an open two-seater's: the vents in the roll-hoop fairings behind the seats and the engine cover's side vents
    # (`bodyVent_a`), with their honeycomb (`bodyHoneycomb_alpha_a`)
    "bodyvent_a": "body", "bodyhoneycomb_alpha_a": "body",
    # the car's own underside (a floor pan, on a car of 15 cm ground clearance): FM4's drop shadow is cast by
    # `undercarriage`; with it the generated flat floor is left out (build_models), which, drawn across the whole
    # footprint, showed under the raised car and cut through the tyres
    "undercarriage_a": "undercarriagea",
}
# Per car (the registry's "part_map", {FM2023 file base: FM4 part}) over PARTS: the same file name can sit at the
# other end of another car (the NSX's trunkbay_a is its front trunk, a front-engined car's the boot under its tail).
COCKPIT_PARTS = {"hooda", "glassF", "glassLF", "glassRF", "mirrorL", "mirrorR", "steering_wheel", "seatL", "seatR",
                 "interior", "a_pillar", "cagerace"}      # the R8: cagerace LOD0 in _cockpit, LOD1-5 in .carbin
COCKPIT_COPY = "@cockpit"           # piece-name suffix: a kit part's eye-facing copy, written to _cockpit.carbin


def is_cockpit_part(part):
    """A part of the cockpit file: a moving piece of the hood (`hooda_*`) goes where `hooda` goes, so the driver sees it and
    it moves in both views, as FM4's Chevelle's cowl flap `hooda_vent` (in its _cockpit and lower-LOD files, no _lod0)."""
    return part in COCKPIT_PARTS or part.startswith("hooda_")


LEFT_OUT = re.compile(r"(_race|_wide|damage_|^plateus_a$|^wingcustom_a$|^glass(l|r)rint_a$|^glassrint_a$|"
                      r"skeleton|^acu_|_library)", re.I)


def port_part_of(car):
    """port_part(base, interior) -> the FM4 part a registry car puts a stock source file in, or None when the port leaves
    it out: Source.load's rule (the part map over PARTS, LEFT_OUT unless the car maps the file, an unmapped interior
    file in `interior`), for kitplan.plan."""
    pm = {**PARTS, **car.get("part_map", {})}
    own = set(car.get("part_map", {}))

    def port_part(base, interior):
        if LEFT_OUT.search(base) and base not in own:
            return None
        return pm.get(base, "interior" if interior else None)
    return port_part

# Fixed swatches (RGBA texels of the atlas).  PAINT has alpha 0: FM4's body shader shows the car's paint there
# (the donor's nodamage sheet: white, alpha 0 over the painted panels; badges and art at alpha 255).
PAINT = (255, 255, 255, 0)
CLEAR = (233, 232, 233, 0)       # FM4's clear window / lens texel (the donor's)
FLOOR = (20, 20, 20, 255)
LENS_RED = (170, 12, 14, 255)
LENS_AMBER = (240, 130, 10, 255)
LAMP = (238, 238, 236, 255)
LAMP_RED = (210, 18, 18, 255)
CARBON = (34, 34, 37, 255)
RIM_SILVER = (172, 174, 178, 255)  # FM2023's wheel paint is a mask for the rim colour the player picks
ATLAS = 512                        # the wheel's own sheet (build_wheel)
CELLS = 16                         # swatch cells per row; 8 rows (128 colours) in the sheet's top-left
# The car's sheets (interior textures): one sheet in every LOD0 texture (interior_lod0,
# nodamage_lod0, damage_lod0, lights_lod0, damagelights_lod0), halved for LOD1-5.  FM4's cockpit materials read
# interior_lod0 (Shared.zip textures.xml: CockpitInteriorHiSampler = Interior_LOD0.xds for "Cockpit &
# !SuperLOD"); the outside reads nodamage / lights / damage.  The top-left SHEET/2 x SHEET/4 holds the cells (32
# texels, as the 512 sheet held them before), the rest pictures: the brake rotor's face and the calliper badge
# (PICTURE, as before) and FM2023's interior decals and dial faces (DECAL_MAX_DENSITY: about 150,000 texels on
# the NSX).  1024 holds them with room to spare; 2048 for interior_lod0 alone (FM4's R8 keeps nodamage_lod0 at
# 2048, interior_lod0 at 512) would add 4.2 MB for no sharper picture at that density.  With a livery layout
# (below) the outside's sheets and interior_lod0 differ in one square: the paint's livery layout outside, the
# interior's pictures inside; the cells and the brakes' pictures are the same in both.
SHEET = 1024
PICTURE = 256                      # a baked picture's side (the rotor's face; the calliper badge's width)
PICTURE_PAD = 4                    # texels of edge replication round each picture (mip filtering)

# The livery (decals).  FM4 draws a car's
# vinyls into its body texture's own UV0 layout: the livery render blits each side's vinyls into the pristine and
# damage copies of nodamage_lod0 / damage_lod0, at their size (BlitPreMultipliedLiveryToPristine / ToDamage, the
# livery effect in default.xex; an F10 of the livery editor, frame-10337: every car draw samples a 2048 x 2048
# 8888 copy of the Ferrari's nodamage_lod0 with the vinyls in it, alpha 1 under them), and the body shows that
# texture where its alpha is set, the paint where it is 0.  So every painted triangle needs a UV0 of its own, as
# FM4's bodies have (the R8: 43,301 body triangles over 23 % of the sheet, no texel shared by both sides, UV1 all
# zero).  FM2023's paint meshes carry exactly that: TEXCOORD set 3 is a whole-car livery layout (the NSX: 18
# part files in one 0..1 square, 27 % covered, no texel shared by surfaces over 15 cm apart; the parts that take
# no livery - door jambs, sills, mirrors - all on one point), on every LOD and kit file.  A paint triangle on one
# swatch texel (the converter's way before) left the livery nothing to draw into: no decal ever showed.
# The layout must stay where it is in the texture: FM4 does not project the vinyls onto the panels, it draws each
# view's canvas flat into the texture inside that view's masks.xml rectangle and mask (frame-10337: the Ferrari's
# top-view vinyls lie undistorted in its pristine copy, inside its Top rectangle).  The masks and rectangles are
# texture space: the R8's UV0 charts lie inside its five masks, each view a flat projection of the car, and
# FM2023's TEXCOORD 3 charts lie inside FM2023's own masks the same way.  So the paint's UV0 is TEXCOORD 3 as it
# is; moved or scaled (an earlier build put it in a 752-texel square) every panel reads its vinyls from the wrong place of
# the canvas and the views' rectangle / mask edges cut them in the middle of a panel (a
# top-view decal on the front corner cut off in a stepped line).
LIVERY_UVSET = 3                   # FM2023's livery TEXCOORD set (modelbin.py: Mesh "uv")
LIVERY_POINT = 1e-10               # a set-3 triangle of less UV area is one of the no-livery parts' point
# The cells and the outside's pictures (the brakes': FM4's rotors read nodamage - the Ferrari's pristine copy
# holds its rotor disc) go where the livery never draws: outside every mask, masks.xml rectangle and paint chart,
# LIVERY_MARGIN texels clear of them (filtering, mips), found on a LIVERY_BLOCK grid (SHEET texels).  FM4's R8
# keeps its own art there too (the top quarter of its sheet holds no view).  interior_lod0, which only cockpit
# materials read (fm4-car-porting-rules.md, "Interior sheet"), keeps the whole sheet but the cells for the
# interior's pictures.
LIVERY_BLOCK = 4
LIVERY_MARGIN = 8
FM4_MASK_CANVAS = 1024             # masks.xml's canvas: column 512 + x, row 512 - y (FM4's and FM2023's masks)
# The outside's sheets at twice the sheet: nodamage_lod0 / damage_lod0 (the livery's resolution) as FM4's R8 has
# them; the NSX's layout then has 260 texels per metre of paint (the R8's: 346; at 1024: 130), and the outside's
# pictures keep their texels in the room the views leave.  lights_lod0 / damagelights_lod0 at SHEET, the lower
# LODs' sheets SHEET / 2, the same normalised layout.
LIVERY_SCALE = 2


class Atlas:
    """Flat colour swatches (one cell per distinct RGBA) and pictures in one sheet `size` square, used by every
    texture sheet of the car (nodamage, damage, lights, damagelights, interior), so a material finds its
    colour whichever it reads.  Cells `cell` texels square in a CELLS-wide grid from the top-left corner (8
    rows); pictures packed in the rest (MaxRects, best short side), each with PICTURE_PAD texels of its own
    edge round it.  livery (livery_area: the blocks FM4's livery render may draw into): two sheets that share
    the cells.  The outside's (rgba(exterior=True): nodamage, damage, lights, damagelights; ext_size texels)
    is PAINT under the body's livery layout, which keeps its own place (livery_uv), with the cells and its
    pictures (sheet "exterior": the brakes') where the livery never draws; interior_lod0 (rgba()) has the
    interior's pictures (sheet "interior") anywhere but the cells.  The cell grid then goes where it fits:
    the largest cells (32, 16 or 8 texels) whose grid of 128 leaves room for a PICTURE outside.  Without a
    livery both sheets are one, the cells in a CELLS-wide grid at the top-left."""

    def __init__(self, size=SHEET, cell=SHEET // 32, livery=None):
        self.size, self.cell = size, cell
        self.cells = OrderedDict()
        self.late = set()                     # swatch colours numbered from the grid's end (uv)
        self.images = OrderedDict()          # key -> (x, y, w, h, RGBA bytes w x h), in its sheet's texels
        self.sheet = {}                       # key -> "interior" / "exterior" (with a livery), else "both"
        self.livery = livery is not None
        self.opaque = []                      # livery-layout UV triangles drawn opaque on the outside sheet (STRIPE_LIVERY)
        # their colour and growth (fill_opaque): STRIPE_SCHEME_CELL and 1.5 texels, or registry paint_stripes' cell
        self.opaque_rgba, self.opaque_grow = STRIPE_SCHEME_CELL, 1.5
        # registry paint_stripes "aa" (paint_stripe_coverage): (texel indices, alphas 1..255) drawn in place of the grown
        # opaque fill - the stripes' edges as coverage, as FM4's own striped bodies have them
        self.opaque_alpha = None
        self.cols, self.grid = CELLS, (0, 0)  # the cell grid: cells per row, top-left corner (sheet texels)
        self.ext_size = size
        if not self.livery:
            cw, ch = CELLS * cell, (CELLS // 2) * cell
            self.free = [(cw, 0, size - cw, size), (0, ch, size, size - ch)]   # interior_lod0's (or the one sheet's)
            return
        self.ext_size = size * LIVERY_SCALE
        self.blocks = size // LIVERY_BLOCK
        self.taken = bytearray(livery)        # the outside sheets' blocks in use (the livery's, then ours)
        n = CELLS * CELLS // 2
        need = -(-(PICTURE + 2 * PICTURE_PAD) // (LIVERY_SCALE * LIVERY_BLOCK))
        # registry livery_exact_area: a layout that leaves no PICTURE square anywhere (livery_area_exact) still builds
        # when a half-size one fits - the brakes' pictures then take their 128 fallbacks (the rotor's disc, the badge)
        for need in ((need, -(-(PICTURE // 2 + 2 * PICTURE_PAD) // (LIVERY_SCALE * LIVERY_BLOCK)))
                     if LIVERY_EXACT else (need,)):
            if self._fit_cells(size, n, need):
                return
        raise ConvError("the livery layout leaves no room for the swatch cells and the brakes' pictures")

    def _fit_cells(self, size, n, need):
        """Places the cell grid (the largest cells whose grid leaves a free `need`-block square) or returns False."""
        for c in (size // 32, size // 64, size // 128):
            for cols in range(CELLS, 3, -1):
                rows = -(-n // cols)
                bw, bh = cols * c // LIVERY_BLOCK, rows * c // LIVERY_BLOCK
                at = self._find(self.taken, bw, bh, max(1, c // LIVERY_BLOCK))
                if at is None:
                    continue
                trial = bytearray(self.taken)
                self._mark(trial, at, bw, bh)
                if self._largest_square(trial) < need:
                    continue
                self.cell, self.cols, self.taken = c, cols, trial
                self.grid = (at[0] * LIVERY_BLOCK, at[1] * LIVERY_BLOCK)
                self.free = self._carve([(0, 0, size, size)], *self.grid, cols * c, rows * c)
                return True
        return False

    def _find(self, grid, bw, bh, step=1):
        """Top-left (bx, by) of the first free bw x bh blocks of `grid` (row by row, on `step`), or None.  In C when the
        library is there (newer_native.find_free); _find_py the reference."""
        nat = _newer_native()
        got = nat.find_free(grid, self.blocks, bw, bh, step) if nat else None
        if got is None or nat.CHECK:
            ref = self._find_py(grid, bw, bh, step)
            if got is not None:
                nat.check("find_free", got if got is not False else None, ref)
            return ref
        return got if got is not False else None

    def _find_py(self, grid, bw, bh, step=1):
        g = self.blocks
        sat = [0] * ((g + 1) * (g + 1))      # summed-area table
        for y in range(g):
            run = 0
            o, p = (y + 1) * (g + 1), y * (g + 1)
            for x in range(g):
                run += grid[y * g + x]
                sat[o + x + 1] = sat[p + x + 1] + run
        for by in range(0, g - bh + 1, step):
            for bx in range(0, g - bw + 1, step):
                a, b = by * (g + 1), (by + bh) * (g + 1)
                if sat[b + bx + bw] - sat[a + bx + bw] - sat[b + bx] + sat[a + bx] == 0:
                    return bx, by
        return None

    def _mark(self, grid, at, bw, bh):
        g = self.blocks
        for by in range(at[1], at[1] + bh):
            grid[by * g + at[0]:by * g + at[0] + bw] = b"\x01" * bw

    def _largest_square(self, grid):
        """The side in blocks of the largest free square of `grid`."""
        g = self.blocks
        prev, best = [0] * (g + 1), 0
        for y in range(g):
            cur = [0] * (g + 1)
            row = grid[y * g:(y + 1) * g]
            for x in range(g):
                if not row[x]:
                    cur[x + 1] = 1 + min(prev[x], prev[x + 1], cur[x])
                    if cur[x + 1] > best:
                        best = cur[x + 1]
            prev = cur
        return best

    def uv(self, rgba):
        rgba = tuple(rgba)
        i = self.cells.get(rgba)
        if i is None:
            # a `late` colour takes the grid's last free cell, so adding it moves no other cell (the defroster wires'
            # copper on cars frozen without them: build_models)
            n, late = CELLS * CELLS // 2, sum(1 for c in self.cells if c in self.late)
            i = n - 1 - late if rgba in self.late else len(self.cells) - late
            if i >= n or i < 0 or i in self.cells.values():
                raise ConvError(f"more than {n} distinct swatch colours")
            self.cells[rgba] = i
        return ((self.grid[0] + (i % self.cols + 0.5) * self.cell) / self.size,
                (self.grid[1] + (i // self.cols + 0.5) * self.cell) / self.size)

    @staticmethod
    def livery_uv(u, v):
        """FM2023's livery-layout (u, v) -> sheet UV: the same place (the masks' texture space)."""
        return min(1.0, max(0.0, u)), min(1.0, max(0.0, v))

    @staticmethod
    def _carve(free, x, y, w, h):
        """The free list with the rectangle (x, y, w, h) taken out (maximal rectangles kept)."""
        new = set()
        for fx, fy, fw, fh in free:
            if x >= fx + fw or x + w <= fx or y >= fy + fh or y + h <= fy:
                new.add((fx, fy, fw, fh))
                continue
            if x > fx:
                new.add((fx, fy, x - fx, fh))
            if x + w < fx + fw:
                new.add((x + w, fy, fx + fw - x - w, fh))
            if y > fy:
                new.add((fx, fy, fw, y - fy))
            if y + h < fy + fh:
                new.add((fx, y + h, fw, fy + fh - y - h))
        return [r for r in new if not any(o != r and o[0] <= r[0] and o[1] <= r[1] and
                                          o[0] + o[2] >= r[0] + r[2] and o[1] + o[3] >= r[1] + r[3]
                                          for o in new)]

    @staticmethod
    def _fit(free, w, h):
        best = None
        for fx, fy, fw, fh in free:
            if w <= fw and h <= fh:
                score = (min(fw - w, fh - h), fy, fx)
                if best is None or score < best[0]:
                    best = (score, fx, fy)
        return None if best is None else best[1:]

    def _alloc(self, w, h, sheet):
        """Top-left (x, y) of a free w x h rectangle (4-texel aligned: DXT blocks) in `sheet`'s free list, taken
        from it."""
        w, h = (w + 3) // 4 * 4, (h + 3) // 4 * 4
        if self.livery and sheet == "exterior":
            k = LIVERY_SCALE * LIVERY_BLOCK               # outside texels per block
            bw, bh = -(-w // k), -(-h // k)
            at = self._find(self.taken, bw, bh)
            if at is None:
                raise ConvError(f"the outside sheet has no room beside the livery layout for a {w} x {h} picture")
            self._mark(self.taken, at, bw, bh)
            return at[0] * k, at[1] * k
        got = self._fit(self.free, w, h)
        if got is None:
            used = sum(v[2] * v[3] for k, v in self.images.items() if self.sheet[k] in (sheet, "both"))
            raise ConvError(f"the {self.size} {sheet if self.livery else ''} sheet has no room for a {w} x {h} "
                            f"picture ({len(self.images)} pictures, {used:,} texels placed)")
        self.free = self._carve(self.free, got[0], got[1], w, h)
        return got

    def place(self, key, make=None, sheet="interior"):
        """(x, y, w, h) in sheet texels of the picture `key` (make(): (w, h, RGBA bytes)), placed on first use;
        later calls need only the key.  sheet: which sheet reads it, "interior" (cockpit materials) or
        "exterior" (see the class; one sheet without a livery)."""
        if key not in self.images:
            w, h, pix = make()
            x, y = self._alloc(w + 2 * PICTURE_PAD, h + 2 * PICTURE_PAD, sheet)
            self.images[key] = (x + PICTURE_PAD, y + PICTURE_PAD, w, h, bytes(pix))
            self.sheet[key] = sheet if self.livery else "both"
        return self.images[key][:4]

    def image(self, key, make=None, sheet="exterior"):
        """A function (u, v) in 0..1 -> sheet UV over the picture `key` (see place; the brakes' pictures)."""
        x, y, w, h = self.place(key, make, sheet)
        s = self.ext_size if self.sheet[key] == "exterior" else self.size
        # texel centres only (no bleeding into the neighbours)
        return lambda u, v: ((x + 0.5 + min(1.0, max(0.0, u)) * (w - 1)) / s,
                             (y + 0.5 + min(1.0, max(0.0, v)) * (h - 1)) / s)

    def cell_box(self, rgba, exterior=False):
        """(x, y, side) in texels of the swatch cell of `rgba` on the outside sheet (exterior) or interior_lod0."""
        ext = exterior and self.livery
        k = (self.ext_size if ext else self.size) // self.size
        i = self.cells[tuple(rgba)]
        return (self.grid[0] * k + (i % self.cols) * self.cell * k, self.grid[1] * k + (i // self.cols) * self.cell * k,
                self.cell * k)

    def rgba(self, exterior=False, opaque=True, recolour=None):
        """The sheet's RGBA bytes: interior_lod0's (size), or with `exterior` the outside's (ext_size; see the
        class).  opaque=False leaves Atlas.opaque out (the plain colours' body texture, STRIPE_LIVERY).  recolour:
        (rgb, keys) - those pictures in that colour, their alpha kept (a factory colour's own sheet, DECAL_RECOLOUR_SHEETS)."""
        ext = exterior and self.livery
        size = self.ext_size if ext else self.size
        img = bytearray(bytes(PAINT) * (size * size)) if ext else bytearray(size * size * 4)
        k = size // self.size
        cell = self.cell * k
        for rgba, i in self.cells.items():
            cx, cy = self.grid[0] * k + (i % self.cols) * cell, self.grid[1] * k + (i // self.cols) * cell
            row = bytes(rgba) * cell
            for y in range(cy, cy + cell):
                o = (y * size + cx) * 4
                img[o:o + cell * 4] = row
        if ext and self.opaque and opaque and self.opaque_alpha is not None:
            idx, alpha = self.opaque_alpha
            r, g, b = self.opaque_rgba[:3]
            for i, a in zip(idx, alpha):
                img[4 * i:4 * i + 4] = bytes((r, g, b, a))
        elif ext and self.opaque and opaque:
            fill_opaque(img, size, self.opaque, self.opaque_rgba, self.opaque_grow)
        p = PICTURE_PAD
        for key, (x, y, w, h, pix) in self.images.items():
            if self.sheet[key] == ("interior" if exterior else "exterior"):
                continue
            # recolour: one (rgb, keys[, hide]) or a list of them (the first whose keys hold the picture)
            op = next((o for o in (recolour if isinstance(recolour, list) else [recolour] if recolour else [])
                       if key in o[1]), None)
            if op is not None and len(op) > 2 and op[2]:
                # (rgb or None, keys, True): those pictures left out, their alpha 0, the colour kept (registry
                # colours_extra decal_hide: a cut-out badge then draws nothing on that colour)
                hid = bytearray(pix)
                hid[3::4] = bytes(len(pix) // 4)
                pix = bytes(hid)
            elif op is not None:
                rgb = bytes(op[0][:3])
                pix = b"".join(rgb + pix[i + 3:i + 4] for i in range(0, len(pix), 4))
            for r in range(-p, h + p):
                sr = min(h - 1, max(0, r)) * w * 4
                line = pix[sr:sr + w * 4]
                o = ((y + r) * size + x) * 4
                img[o - p * 4:o] = line[:4] * p
                img[o:o + w * 4] = line
                img[o + w * 4:o + (w + p) * 4] = line[-4:] * p
        return img


def fill_opaque(img, size, tris, rgba, grow=1.5):
    """Draws `tris` (UV triangles, 0..1) into the RGBA sheet `img` (size square) in `rgba`, each grown by `grow` texels
    (the bilinear filter at their edges: a texel within sqrt 2 of an edge point is read there). A texel is drawn
    when its centre is inside the triangle or within `grow` of one of its edges, as a segment: the corners grow
    round. Testing each edge's line alone spiked past every sharp corner of the thin stripe triangles, and the
    body under the stripe reads the same texels: notches along the stripe's edges (the striped mid-engine port).
    In C when the library is there (newer_native.fill_opaque), this Python the reference."""
    nat = _newer_native()
    if nat and isinstance(img, bytearray):
        ref = bytearray(img) if nat.CHECK else None
        if nat.fill_opaque(img, size, tris, rgba, grow):
            if ref is not None:
                _fill_opaque_py(ref, size, tris, rgba, grow)
                nat.check("fill_opaque", bytes(img), bytes(ref))
            return
    _fill_opaque_py(img, size, tris, rgba, grow)


def _fill_opaque_py(img, size, tris, rgba, grow=1.5):
    """fill_opaque in Python (the reference)."""
    px = bytes(rgba)
    g2 = grow * grow
    for q in tris:
        pts = [(u * size, v * size) for u, v in q]
        x0 = max(0, int(min(p[0] for p in pts) - grow - 1)); x1 = min(size - 1, int(max(p[0] for p in pts) + grow + 1))
        y0 = max(0, int(min(p[1] for p in pts) - grow - 1)); y1 = min(size - 1, int(max(p[1] for p in pts) + grow + 1))
        area = (pts[1][0] - pts[0][0]) * (pts[2][1] - pts[0][1]) - (pts[2][0] - pts[0][0]) * (pts[1][1] - pts[0][1])
        sign = 1.0 if area >= 0 else -1.0
        edges = []
        for i in range(3):
            (ax, ay), (bx, by) = pts[i], pts[(i + 1) % 3]
            ex, ey = bx - ax, by - ay
            edges.append((ax, ay, ex, ey, ex * ex + ey * ey))
        for y in range(y0, y1 + 1):
            cy = y + 0.5
            for x in range(x0, x1 + 1):
                cx = x + 0.5
                inside = all(sign * (ex * (cy - ay) - ey * (cx - ax)) >= 0.0 for ax, ay, ex, ey, _ in edges)
                if not inside:
                    near = False
                    for ax, ay, ex, ey, l2 in edges:
                        t = ((cx - ax) * ex + (cy - ay) * ey) / l2 if l2 > 0 else 0.0
                        t = 0.0 if t < 0.0 else (1.0 if t > 1.0 else t)
                        dx, dy = cx - (ax + t * ex), cy - (ay + t * ey)
                        if dx * dx + dy * dy <= g2:
                            near = True
                            break
                    if not near:
                        continue
                o = (y * size + x) * 4
                img[o:o + 4] = px


def bleed_rgb(w, h, pix, passes=16):
    """(w, h, RGBA bytes) with every texel of alpha under 128 given the colour of its nearest texel at or over it (grown a
    texel a pass, `passes` times; the rest the mean opaque colour), the alpha kept: a cut-out picture's filtered edge and
    lower mips then blend the picture's own colour, not black."""
    px = bytearray(pix)
    done = bytearray(1 if px[i * 4 + 3] >= 128 else 0 for i in range(w * h))
    if not any(done):
        return w, h, px
    for _ in range(passes):
        grow = []
        for y in range(h):
            for x in range(w):
                i = y * w + x
                if done[i]:
                    continue
                acc, n = [0, 0, 0], 0
                for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                    xx, yy = x + dx, y + dy
                    if 0 <= xx < w and 0 <= yy < h and done[yy * w + xx]:
                        j = (yy * w + xx) * 4
                        acc[0] += px[j]; acc[1] += px[j + 1]; acc[2] += px[j + 2]
                        n += 1
                if n:
                    grow.append((i, tuple(v // n for v in acc)))
        if not grow:
            break
        for i, c in grow:
            px[i * 4:i * 4 + 3] = bytes(c)
            done[i] = 1
    opaque = [i for i in range(w * h) if px[i * 4 + 3] >= 128]
    mean = tuple(sum(px[i * 4 + k] for i in opaque) // len(opaque) for k in range(3))
    for i in range(w * h):
        if not done[i]:
            px[i * 4:i * 4 + 3] = bytes(mean)
    return w, h, px


def _clip_convex_attr(poly, clip):
    """poly (points (a, b, ...): the first two the plane's coordinates, the rest carried along linearly) cut to the convex
    counter-clockwise polygon clip [(a, b), ...] (Sutherland-Hodgman); the subject's own winding is kept."""
    for a, b in zip(clip, clip[1:] + clip[:1]):
        out = []
        for p, q in zip(poly, poly[1:] + poly[:1]):
            sp = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])
            sq = (b[0] - a[0]) * (q[1] - a[1]) - (b[1] - a[1]) * (q[0] - a[0])
            if sp >= 0:
                out.append(p)
            if (sp >= 0) != (sq >= 0):
                t = sp / (sp - sq)
                out.append(tuple(p[k] + t * (q[k] - p[k]) for k in range(len(p))))
        poly = out
        if len(poly) < 3:
            return []
    return poly


def _ccw(poly):
    """poly [(a, b), ...] turned counter-clockwise (positive area) if it is not."""
    area = sum(p[0] * q[1] - q[0] * p[1] for p, q in zip(poly, poly[1:] + poly[:1]))
    return list(poly) if area >= 0 else list(reversed(poly))


def stripe_plan_quads(cfg):
    """Registry "paint_stripes" bands as convex quads in plan [(x, z), ...] (FM2023 car space, front +z): each band
    {"z": [stations], "inner": [|x|], "outer": [|x|], "parts": [FM4 parts] (optional: only those parts' paint, so a
    band stays on its own panel - the lid's off the quarters)} straight between its stations, on the +x side and, with
    "mirror" (default true), its mirror on the -x side.  Returns [(quad, parts or None)]."""
    quads = []
    for b in cfg["bands"]:
        zs, xi, xo = b["z"], b["inner"], b["outer"]
        if not (len(zs) == len(xi) == len(xo) >= 2):
            raise ConvError(f"registry paint_stripes band {b.get('name')}: z, inner and outer need the same 2+ stations")
        own = frozenset(p.lower() for p in b["parts"]) if b.get("parts") else None
        for k in range(len(zs) - 1):
            q = [(xi[k], zs[k]), (xo[k], zs[k]), (xo[k + 1], zs[k + 1]), (xi[k + 1], zs[k + 1])]
            quads.append((_ccw(q), own))
            if cfg.get("mirror", True):
                quads.append((_ccw([(-x, z) for x, z in q]), own))
    return quads


def paint_stripe_tris(faces, cfg, to_src):
    """Registry "paint_stripes": the livery-layout UV triangles under the factory stripes.  faces: (corners in FM4 model
    space, livery UVs per corner, FM4 part) of the outside paint; a face of one of cfg["parts"] facing up (its normal's y
    over cfg["min_up"], default 0.25) is cut in plan by the bands' quads (stripe_plan_quads, FM2023 car space through
    to_src), and each cut piece's UVs taken from the face's own by its corners' weights.  Returns ([UV triangles],
    {part: faces cut})."""
    quads = stripe_plan_quads(cfg)
    parts = {p.lower() for p in cfg["parts"]}
    min_up = float(cfg.get("min_up", 0.25))
    # "skip_boxes": [[x0, y0, z0, x1, y1, z1]] (source car space): faces with their centre in a box are not baked - a panel's
    # flange under the glass lies under a stripe in plan and its texels are a visible face's
    skip_boxes = cfg.get("skip_boxes", ())
    out, n = [], Counter()
    boxes = [(min(p[0] for p in q), max(p[0] for p in q), min(p[1] for p in q), max(p[1] for p in q)) for q, _ in quads]
    for pts, liv, part in faces:
        if part.lower() not in parts:
            continue
        c = cross(vsub(pts[1], pts[0]), vsub(pts[2], pts[0]))
        ln = math.sqrt(dot(c, c))
        if ln < 1e-20 or c[1] / ln < min_up:
            continue
        s = [to_src(p) for p in pts]
        if skip_boxes:
            ce = tuple(sum(p[k] for p in s) / 3 for k in range(3))
            if any(all(b[k] <= ce[k] <= b[k + 3] for k in range(3)) for b in skip_boxes):
                continue
        x0, x1 = min(p[0] for p in s), max(p[0] for p in s)
        z0, z1 = min(p[2] for p in s), max(p[2] for p in s)
        # the plan triangle (x, z) carrying its corners' weights
        subj = [(s[0][0], s[0][2], 1.0, 0.0, 0.0), (s[1][0], s[1][2], 0.0, 1.0, 0.0), (s[2][0], s[2][2], 0.0, 0.0, 1.0)]
        cut = False
        for (q, own), (bx0, bx1, bz0, bz1) in zip(quads, boxes):
            if x1 < bx0 or x0 > bx1 or z1 < bz0 or z0 > bz1 or (own is not None and part.lower() not in own):
                continue
            poly = _clip_convex_attr(subj, q)
            if not poly:
                continue
            uv = [tuple(w[2] * liv[0][k] + w[3] * liv[1][k] + w[4] * liv[2][k] for k in range(2)) for w in poly]
            for k in range(1, len(uv) - 1):
                out.append((uv[0], uv[k], uv[k + 1]))
            cut = True
        if cut:
            n[part] += 1
    return out, n


def band_lettering_polys(zip_path, spec):
    """Registry paint_band "lettering": a word built from an FM2023 car's raised emblem (spec {"from": that car's zip name,
    "file": its emblem file, "select": {"u": [u0, u1], "v": [v0, v1]} (its letters kept by their centre's place in the
    emblem's box, 0..1 left to right and bottom to top, as exterior_replace raised_badges), "length": metres, "height":
    metres, "boxes": [[u0, u1], ...] optional (each kept letter, in reading order, fitted into its own span of the word,
    metres from the word's start; else the word scaled whole to length x height)}).  Each letter's outward faces (its
    top) projected flat in the letter's own plane (its points' least-variance axis: the emblem's panel may curve), its
    width along the emblem's +x (the reading direction seen from behind) and set on one straight baseline.  Returns
    [convex [(u, v), ...]] (triangles) in the word's own metres: u from 0 along the word, v from 0 up."""
    import numpy as np
    tris = []
    for rel, data in modelbin.entries(str(zip_path), (f"*/{spec['file']}.modelbin",)):
        if "__slod" in rel.lower():
            continue
        md = modelbin.Model(data)
        for m in md.meshes:
            if "0" in m["levels"]:
                tris += [[(x, y, -z) for x, y, z in tri] for tri in md.triangles(m)]
    if not tris:
        raise ConvError(f"registry paint_band lettering: no LOD0 faces in {spec['from']} {spec['file']}")
    T = np.array(tris, float)
    P = T.reshape(-1, 3)
    c0 = P.mean(0)
    _, V_ = np.linalg.eigh(np.cov((P - c0).T))
    n0 = V_[:, 0]
    X_, Y_ = np.array([1.0, 0.0, 0.0]), np.array([0.0, 1.0, 0.0])

    def frame(n):
        h = X_ - (X_ @ n) * n
        h /= np.linalg.norm(h)
        v = Y_ - (Y_ @ n) * n - (Y_ @ h) * h
        return h, v / np.linalg.norm(v)
    h0, v0 = frame(n0)
    # letters: pieces of shared corners, kept by their centre's place in the emblem's box
    parent = list(range(len(T)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    seen = {}
    for i, t in enumerate(T):
        for p in t:
            k = _key(tuple(p))
            if k in seen:
                ra, rb = find(seen[k]), find(i)
                if ra != rb:
                    parent[rb] = ra
            else:
                seen[k] = i
    piece = np.array([find(i) for i in range(len(T))])
    S, T2 = (P - c0) @ h0, (P - c0) @ v0
    su = ((T.mean(1) - c0) @ h0 - S.min()) / max(1e-9, np.ptp(S))
    tv = ((T.mean(1) - c0) @ v0 - T2.min()) / max(1e-9, np.ptp(T2))
    sel = spec.get("select", {})
    (ua, ub), (va, vb) = sel.get("u", (0.0, 1.0)), sel.get("v", (0.0, 1.0))
    fn = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    letters = []
    for pid in sorted(set(piece.tolist())):
        ix = np.where(piece == pid)[0]
        if not (ua <= su[ix].mean() <= ub and va <= tv[ix].mean() <= vb):
            continue
        # the letter's top: faces within 60 degrees of the piece's least-variance axis (the walls stand across it)
        Q = T[ix].reshape(-1, 3)
        cq = Q.mean(0)
        _, Vq = np.linalg.eigh(np.cov((Q - cq).T))
        nq = Vq[:, 0]
        un = fn[ix] / np.maximum(np.linalg.norm(fn[ix], axis=1), 1e-20)[:, None]
        top = ix[np.abs(un @ nq) > 0.5]
        if not len(top):
            continue
        hq, vq = frame(nq)
        L2 = np.stack([np.stack([(T[i] - cq) @ hq, (T[i] - cq) @ vq], -1) for i in top])
        # upright: the turn (within 20 degrees) that gives the letter its smallest box - the panel under an emblem curves
        # and leans, so +x laid in each letter's plane leaves it a few degrees off its baseline
        flat = L2.reshape(-1, 2)

        def box_area(deg):
            c_, s_ = math.cos(math.radians(deg)), math.sin(math.radians(deg))
            q = flat @ np.array([[c_, s_], [-s_, c_]])
            return float(np.ptp(q[:, 0]) * np.ptp(q[:, 1]))
        best = min(np.arange(-20.0, 20.01, 0.5), key=box_area)
        best = min(np.arange(best - 0.5, best + 0.501, 0.05), key=box_area)
        c_, s_ = math.cos(math.radians(best)), math.sin(math.radians(best))
        L2 = L2 @ np.array([[c_, s_], [-s_, c_]])
        loc = [[(float(a), float(b)) for a, b in t] for t in L2]
        us = [a for t in loc for a, _ in t]
        vs = [b for t in loc for _, b in t]
        mid_v = (min(vs) + max(vs)) / 2
        at = (cq - c0) @ h0                               # the letter's place along the word (its chord position)
        letters.append((at, [[(a + at, b - mid_v) for a, b in t] for t in loc], min(us) + at, max(us) + at, min(vs) - mid_v,
                        max(vs) - mid_v))
    if not letters:
        raise ConvError(f"registry paint_band lettering: nothing in {spec['file']}'s select box")
    letters.sort(key=lambda q: q[0])
    length, height = float(spec["length"]), float(spec["height"])
    out = []
    if spec.get("boxes"):
        if len(spec["boxes"]) != len(letters):
            raise ConvError(f"registry paint_band lettering: {len(spec['boxes'])} boxes for {len(letters)} letters")
        keep = float(spec.get("keep", 0.0))
        for (_, polys, a0, a1, b0, b1), (u0, u1) in zip(letters, spec["boxes"]):
            u0, u1 = float(u0), float(u1)
            kv = height / max(1e-9, b1 - b0)
            if not keep:
                ku = (u1 - u0) / max(1e-9, a1 - a0)
                out += [_ccw([(u0 + (a - a0) * ku, (b - b0) * kv) for a, b in t]) for t in polys]
                continue
            # "keep": that share of the letter's width each side scaled as its height (stems and corners keep their
            # strokes), the rest of the box's width taken by the letter's middle (a wider letter of the same strokes)
            m = keep * (a1 - a0)
            km = ((u1 - u0) - 2 * kv * m) / max(1e-9, (a1 - a0) - 2 * m)
            if km <= 0:
                raise ConvError("registry paint_band lettering: a box too narrow for its letter's kept sides")
            cuts = [(-10.0, a0 + m), (a0 + m, a1 - m), (a1 - m, 10.0)]

            def fu(a):
                if a <= a0 + m:
                    return u0 + (a - a0) * kv
                if a >= a1 - m:
                    return u1 - (a1 - a) * kv
                return u0 + m * kv + (a - a0 - m) * km
            for t in polys:
                for ca, cb in cuts:
                    got = _clip_convex_attr(list(t), [(ca, -10.0), (cb, -10.0), (cb, 10.0), (ca, 10.0)])
                    if len(got) >= 3:
                        out.append(_ccw([(fu(a), (b - b0) * kv) for a, b in got]))
    else:
        a0, a1 = min(q[2] for q in letters), max(q[3] for q in letters)
        b0, b1 = min(q[4] for q in letters), max(q[5] for q in letters)
        ku, kv = length / max(1e-9, a1 - a0), height / max(1e-9, b1 - b0)
        out += [_ccw([((a - a0) * ku, (b - b0) * kv) for a, b in t]) for q in letters for t in q[1]]
    return out


def paint_band_pieces(faces, cfg, to_src, letters=None):
    """Registry "paint_band": a side band laid on the outside paint as geometry.  cfg {"y0": the band's foot (FM2023 y at
    its start), "slope": its rise per metre along it, "sides": [{"x": -1 or 1 (the car's side), "start_z": FM2023 z of its
    start, "dir": -1 or 1 (its run along z: the band read left to right from outside); optional per side "y0", "slope",
    "shapes" (in place of cfg's: a layout of its own, the bars mirrored with the word still read left to right) and
    "word_u0" (where `letters` start along this side)}], "min_side": a face's |normal x| at least this (default 0.5: the
    shut lines' walls left out), "lift_mm": [per level], "shapes": [{"kind": a name, "polys": [convex [[u, v], ...] in
    metres: u along the band from its start, v up from its foot]}], "lettering": {"v0": the word's foot over the band's,
    "kind" (default "stripe")}}.  letters: band_lettering_polys's word (convex polys, word metres), placed at each side's
    word_u0.  faces: (corners FM4 model space, normals, AO, damage offsets or None, key, level) of the outside paint.
    Returns [(key, level, kind, corners, normals, AO, damage)] - each piece lifted off its face along the face's own
    normals."""
    lifts = [float(v) / 1000 for v in cfg.get("lift_mm", (1.5, 1.5, 2.0, 3.0, 4.0, 4.0))]
    min_side = float(cfg.get("min_side", 0.5))
    out = []
    for side in cfg["sides"]:
        sx, z0, dr = side["x"], float(side["start_z"]), side["dir"]
        y0, slope = float(side.get("y0", cfg.get("y0"))), float(side.get("slope", cfg.get("slope", 0.0)))
        shapes = [(sh["kind"], [_ccw([tuple(p) for p in poly]) for poly in sh["polys"]])
                  for sh in side.get("shapes", cfg.get("shapes", ()))]
        if letters and "word_u0" in side:
            lu, lv = float(side["word_u0"]), float((cfg.get("lettering") or {}).get("v0", 0.0))
            shapes.append(((cfg.get("lettering") or {}).get("kind", "stripe"),
                           [[(a + lu, b + lv) for a, b in poly] for poly in letters]))
        allp = [p for _, ps in shapes for poly in ps for p in poly]
        umin, umax = min(p[0] for p in allp), max(p[0] for p in allp)
        vmin, vmax = min(p[1] for p in allp), max(p[1] for p in allp)
        # each piece's box: a face meets only the pieces whose box its own overlaps (the same test as the band's)
        boxes = [[(min(p[0] for p in poly), max(p[0] for p in poly), min(p[1] for p in poly), max(p[1] for p in poly))
                  for poly in polys] for _, polys in shapes]
        for pts, ns, ao, dmg, key, lvl in faces:
            if lvl >= len(lifts):
                continue
            c = cross(vsub(pts[1], pts[0]), vsub(pts[2], pts[0]))
            ln = math.sqrt(dot(c, c))
            if ln < 1e-20 or c[0] / ln * sx < min_side:
                continue
            s = [to_src(p) for p in pts]
            uvs = [((p[2] - z0) * dr, p[1] - (y0 + slope * (p[2] - z0) * dr)) for p in s]
            if (max(u for u, _ in uvs) < umin or min(u for u, _ in uvs) > umax or max(v for _, v in uvs) < vmin
                    or min(v for _, v in uvs) > vmax):
                continue
            subj = [(uvs[k][0], uvs[k][1]) + tuple(1.0 if j == k else 0.0 for j in range(3)) for k in range(3)]
            fu0, fu1 = min(u for u, _ in uvs), max(u for u, _ in uvs)
            fv0, fv1 = min(v for _, v in uvs), max(v for _, v in uvs)
            for (kind, polys), bxs in zip(shapes, boxes):
                for poly, (pu0, pu1, pv0, pv1) in zip(polys, bxs):
                    if fu1 < pu0 or fu0 > pu1 or fv1 < pv0 or fv0 > pv1:
                        continue
                    got = _clip_convex_attr(subj, poly)
                    if not got:
                        continue
                    corner = []
                    for g in got:
                        w = g[2:]
                        nn = norm(tuple(sum(w[k] * ns[k][j] for k in range(3)) for j in range(3))) or (c[0] / ln, c[1] / ln, c[2] / ln)
                        p = tuple(sum(w[k] * pts[k][j] for k in range(3)) + nn[j] * lifts[lvl] for j in range(3))
                        a_ = sum(w[k] * (ao[k] if ao else 1.0) for k in range(3))
                        d_ = tuple(sum(w[k] * dmg[k][j] for k in range(3)) for j in range(3)) if dmg else None
                        corner.append((p, nn, a_, d_))
                    for k in range(1, len(corner) - 1):
                        tri = (corner[0], corner[k], corner[k + 1])
                        out.append((key, lvl, kind, tuple(q[0] for q in tri), [q[1] for q in tri], tuple(q[2] for q in tri),
                                    tuple(q[3] for q in tri) if dmg else None))
    return out


def livery_area(src, tris):
    """The blocks (bytearray SHEET / LIVERY_BLOCK square, 1 = taken) of the outside sheets that FM4's livery
    render may draw into or the body reads: FM2023's five masks (each row from its first to its last set
    texel), the masks.xml rectangles of the valid views (FM4_MASK_CANVAS) and the paint triangles' livery-layout
    bounds (`tris`: Tri with .liv), each LIVERY_MARGIN texels wider."""
    if LIVERY_EXACT:
        return livery_area_exact(src, tris)
    g = SHEET // LIVERY_BLOCK
    area = bytearray(g * g)
    m = LIVERY_MARGIN / SHEET

    def mark(x0, y0, x1, y1):                         # a 0..1 rectangle
        bx0, bx1 = max(0, int((x0 - m) * g)), min(g - 1, int((x1 + m) * g))
        by0, by1 = max(0, int((y0 - m) * g)), min(g - 1, int((y1 + m) * g))
        if bx1 >= bx0:
            for by in range(by0, by1 + 1):
                area[by * g + bx0:by * g + bx1 + 1] = b"\x01" * (bx1 - bx0 + 1)

    for t in tris:
        q = t.liv
        if q and abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) -
                     (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) / 2 > LIVERY_POINT:
            mark(min(c[0] for c in q), min(c[1] for c in q), max(c[0] for c in q), max(c[1] for c in q))
    half = FM4_MASK_CANVAS / 2
    for rel, data in modelbin.entries(str(src.zip), ("liverymasks/*",)):
        name = rel.rsplit("/", 1)[-1].lower()
        if name.endswith(".swatchbin"):
            w, h, px = modelbin.swatch_rgba(data)
            grey = bytes(px[0::4])
            for y in range(h):
                row = grey[y * w:(y + 1) * w]
                rest = row.lstrip(b"\x00")
                if rest:
                    mark((w - len(rest)) / w, y / h, (len(row.rstrip(b"\x00")) - 1) / w, y / h)
        elif name == "masks.xml":
            for e in re.finditer(r"<(\w+)\s([^>]*)>", data.decode("latin-1")):
                a = dict(re.findall(r'(\w+)="([^"]*)"', e.group(2)))
                if a.get("valid") != "true" or not all(k in a for k in ("left", "right", "top", "bottom")):
                    continue
                xs = sorted(half + float(a[k]) for k in ("left", "right"))
                ys = sorted(half - float(a[k]) for k in ("top", "bottom"))
                mark(xs[0] / FM4_MASK_CANVAS, ys[0] / FM4_MASK_CANVAS, xs[1] / FM4_MASK_CANVAS,
                     ys[1] / FM4_MASK_CANVAS)
    return area


def in_blocks(area, q):
    """Whether the livery-layout UV triangle q's bounds lie wholly on set blocks of a livery_area map."""
    g = SHEET // LIVERY_BLOCK
    bx0, bx1 = max(0, int(min(c[0] for c in q) * g)), min(g - 1, int(max(c[0] for c in q) * g))
    by0, by1 = max(0, int(min(c[1] for c in q) * g)), min(g - 1, int(max(c[1] for c in q) * g))
    return all(area[by * g + bx] for by in range(by0, by1 + 1) for bx in range(bx0, bx1 + 1))


# registry "kits_keep_stock_layout": true - kits added to a car built and frozen without them: the stock car's
# sheets and black insides stay as they were.  The kits' paint takes no room on the livery layout's map of what is taken
# (livery_area: their charts moved the swatch cells, so every no-livery paint part read the damage sheet elsewhere) and
# is no chart of the damage sheet (more paint texels re-seeded its scrape streaks over the stock panels): a kit paint
# triangle keeps its livery UVs where its chart lies inside the views' masks (never cells or pictures; FM4's livery
# render draws there), else the paint swatch.  black_inside_copies' zones and black swatch come from the stock parts
# (a splitter further forward and lower moved the zones).  Unset, the kits are laid out with the stock parts, as on
# every port that had its kits from its first build.  A list of FM4 kit part names (["wingb"]) treats only those kits so:
# a car that had kits when frozen and gets another later keeps its earlier kits laid out as they were
KITS_KEEP_STOCK = False


def keep_stock_kits(kits):
    """(FM4 kit part names, FM2023 kit file bases) that registry kits_keep_stock_layout lays out apart from the stock car."""
    if not KITS_KEEP_STOCK or not kits:
        return set(), set()
    parts, files = set(), set()
    for k, names in kit_parts_of(kits):
        if KITS_KEEP_STOCK is True or set(names) & set(KITS_KEEP_STOCK):
            parts.update(names)
            files.update(s.split("[")[0].lower() for s in k.get("add", []))
            files.update(b.lower() for b in (k.get("replace") or {}).values())
    return parts, files

# registry "livery_exact_area": true - livery_area_exact for a car whose livery layout fills its sheet so far that the
# masks' row spans and the views' rectangles leave no free square for the cells and the brakes' pictures (six valid
# views, the Top one the sheet's whole width: the build stopped "the livery layout leaves no room").  Unset, livery_area
# as when the earlier ports were frozen
LIVERY_EXACT = False

# a car read from Forza Horizon 5 (build sets it): its wheels' `detail` metal is the hub cap's badge (wheel_material)
FH5_WHEEL_DETAIL = False
# a car read from Forza Horizon 5 (build sets it): a tail-area lamp on the reversing channel (LIGHT_CHANNEL 1) is the
# reversing lamp whatever its emissive colour.  FH5 tints its white lamps warm (a 1960s roadster's reversing lamp
# lights_smooth_CH1_b: (1.0, 0.665, 0.418), its tail lamp on 32, its indicator on 71), so white_emitter's test, every
# channel over 0.9, missed it and the clear lower section lit red with the brakes (the 3D viewer's night mode)
FH5_REVERSE_CHANNEL = False

def _livery_blocks_py(livs, g, area):
    """livery_area_exact's paint triangles in Python (the reference of newer_native.livery_blocks): each Tri.liv's
    blocks marked in area (g x g) in place."""
    for q in livs:
        if not q or abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) -
                        (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) / 2 <= LIVERY_POINT:
            continue
        pts = [(min(1.0, max(0.0, c[0])) * g, min(1.0, max(0.0, c[1])) * g) for c in q]
        y0, y1 = min(p[1] for p in pts), max(p[1] for p in pts)
        for by in range(max(0, int(y0)), min(g - 1, int(y1)) + 1):
            lo, hi = max(y0, by), min(y1, by + 1)    # the triangle's x extent inside this block row
            xs = [p[0] for p in pts if lo <= p[1] <= hi]
            for a, b in ((pts[0], pts[1]), (pts[1], pts[2]), (pts[2], pts[0])):
                if a[1] != b[1]:
                    for yy in (lo, hi):
                        k = (yy - a[1]) / (b[1] - a[1])
                        if 0.0 <= k <= 1.0:
                            xs.append(a[0] + k * (b[0] - a[0]))
            if xs:
                bx0, bx1 = max(0, int(min(xs))), min(g - 1, int(max(xs)))
                area[by * g + bx0:by * g + bx1 + 1] = b"\x01" * (bx1 - bx0 + 1)


def livery_area_exact(src, tris):
    """livery_area from what FM4's livery render really draws and the body really reads: the masks' own texels (FM4
    draws each view's canvas into its rectangle only where that view's mask is set - the rectangles overlap and the
    masks keep the views apart), not their row spans or rectangles, and each paint triangle's own
    blocks (scan-converted per block row: a long thin triangle from the no-livery point to a chart marks a line, not
    its bounding box), then LIVERY_MARGIN wider all round."""
    g = SHEET // LIVERY_BLOCK
    area = bytearray(g * g)
    for rel, data in modelbin.entries(str(src.zip), ("liverymasks/*",)):
        if not rel.lower().endswith(".swatchbin"):
            continue
        w, h, px = modelbin.swatch_rgba(data)
        grey = bytes(px[0::4])
        sx, sy = w // g, h // g
        for by in range(g):
            rows = [grey[(by * sy + k) * w:(by * sy + k + 1) * w] for k in range(sy)]
            for bx in range(g):
                if area[by * g + bx]:
                    continue
                if any(r[bx * sx:(bx + 1) * sx].strip(b"\x00") for r in rows):
                    area[by * g + bx] = 1
    # the triangle loop in C when the library is there (newer_native.livery_blocks); the loop below the
    # reference
    nat = _newer_native()
    c_area = bytearray(area) if nat else None
    if c_area is not None and not nat.livery_blocks([t.liv for t in tris], g, LIVERY_POINT, c_area):
        c_area = None
    if c_area is not None and not nat.CHECK:
        area[:] = c_area
    else:
        _livery_blocks_py([t.liv for t in tris], g, area)
        if c_area is not None:
            nat.check("livery_blocks", bytes(c_area), bytes(area))
    r = -(-LIVERY_MARGIN // LIVERY_BLOCK)
    wide = bytearray(g * g)                           # the margin: across, then down
    for y in range(g):
        row = area[y * g:(y + 1) * g]
        for x in range(g):
            if row[x]:
                x0, x1 = max(0, x - r), min(g, x + r + 1)
                wide[y * g + x0:y * g + x1] = b"\x01" * (x1 - x0)
    out = bytearray(g * g)
    for y in range(g):
        for yy in range(max(0, y - r), min(g, y + r + 1)):
            row = wide[yy * g:(yy + 1) * g]
            if any(row):
                out[y * g:(y + 1) * g] = bytes(a | b for a, b in zip(out[y * g:(y + 1) * g], row))
    return out


def _lin(v):
    v /= 255.0
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def _srgb(v):
    v = max(0.0, min(1.0, v))
    return round(255 * (v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055))


class Mat:
    """An FM2023 material instance resolved against its base material: family (from the shader and the base
    material's library folder) and colour (sRGB: the tint parameter x the mean of the base-colour texture,
    in linear light), or None when the material has neither."""
    __slots__ = ("name", "base", "shader", "family", "colour", "eff", "off_paint", "outside", "wires", "clear", "tile",
                 "relief")

    def __init__(self, name, base="", shader="", family="standard", colour=None, eff=None):
        self.name, self.base, self.shader, self.family, self.colour = name, base, shader, family, colour
        self.eff = eff or {}                 # the effective parameters {hash: (type, value)}
        self.off_paint = False               # a livery sticker over carbon or a grille (Source.sticker_shading)
        self.outside = False                 # an outside label with a picture (outside_label; Source.load)
        self.wires = False                   # a defroster's wires as geometry (defrost_wires; Source.load)
        self.clear = False                   # a lower-detail decal left out of the models (outside_clear_decal)
        self.tile = False                    # a woven pattern as a repeating picture (registry fabric_tiles; tile_kind)
        self.relief = False                  # a metal drawn on badge2 with its normal map's relief (registry relief_metals)


def family_of(base, shader):
    b, s = base.lower(), shader.lower().rsplit("\\", 1)[-1]
    for key, fam in (("wheelpaint", "wheelpaint"),):
        if key in b:
            return fam
    for key, fam in (("automotive_paint", "paint"), ("blackhole", "blackhole"), ("carbonfiber", "carbon"),
                     ("wheelblur", "blur"), ("car_glass", "glass"), ("car_window", "glass"), ("reflector", "reflector"),
                     ("emissive", "emitter"), ("car_mirror", "mirror"), ("digitalscreen", "screen"),
                     ("car_label", "label"), ("interiorlod1", "interiorlod"), ("nodraw", "nodraw"),
                     ("licenseplate", "plate"), ("brakerotor", "rotor")):
        if key in s:
            return fam
    for key, fam in (("undercarriage", "under"), ("\\detail\\grille", "grille"), ("\\metal\\chrome", "chrome"),
                     ("\\metal\\", "metal"),
                     ("\\rubber\\", "rubber"), ("\\fabric\\", "fabric"), ("\\leather\\", "leather")):
        if key in b:
            return fam
    return "standard"


class MaterialLib:
    """FM2023's shared material and texture library, read in place from the player's install:
    media\\base\\cars\\_library\\materials.zip (base materials), media\\pcfamily\\cars\\_library\\textures.zip."""

    def __init__(self, install):
        from fzip import FZip
        self.mz = FZip(Path(install) / "media" / "base" / "cars" / "_library" / "materials.zip")
        self.tz = FZip(Path(install) / "media" / "pcfamily" / "cars" / "_library" / "textures.zip")
        self.minfo = {i.filename.lower(): i for i in self.mz.infos()}
        self.tinfo = {i.filename.lower(): i for i in self.tz.infos()}
        self.bases, self.means = {}, {}

    def close(self):
        self.mz.close()
        self.tz.close()

    def base(self, game_path):
        key = game_path.lower().split("materials\\", 1)[-1].replace("\\", "/")
        if key not in self.bases:
            info = self.minfo.get(key)
            self.bases[key] = modelbin.material_base(self.mz.read(info)) if info else ("", {})
        return self.bases[key]

    def mean(self, game_path):
        key = game_path.lower().split("textures\\", 1)[-1].replace("\\", "/")
        if key not in self.means:
            info = self.tinfo.get(key)
            try:
                self.means[key] = modelbin.swatch_mean(self.tz.read(info)) if info else None
            except ValueError:                       # an uncompressed or unknown texture format
                self.means[key] = None
        return self.means[key]

    def params(self, data):
        """{hash: (type, value)}: a material instance's parameters over its base material's."""
        got = modelbin.material_instance(data)
        if got is None:
            return {}
        base_path, over = got
        eff = dict(self.base(base_path)[1])
        eff.update(over)
        return eff

    def texture(self, game_path, size, square=True):
        """(RGBA bytes) of a library texture at the mip level `size` texels wide (square: and high), or None;
        square=False: (width, height, RGBA bytes)."""
        key = game_path.lower().split("textures\\", 1)[-1].replace("\\", "/")
        info = self.tinfo.get(key)
        if info is None:
            return None
        data = self.tz.read(info)
        w = modelbin.swatch_info(data)[0]
        level = max(0, (w // size).bit_length() - 1)
        tw, th, rgba = modelbin.swatch_rgba(data, level)
        if not square:
            return (tw, th, bytes(rgba)) if tw == size else None
        return bytes(rgba) if (tw, th) == (size, size) else None

    def resolve(self, name, data):
        got = modelbin.material_instance(data)
        if got is None:
            return Mat(name)
        base_path, over = got
        shader, params = self.base(base_path)
        eff = dict(params)
        eff.update(over)
        tint = eff.get(modelbin.PARAM_COLOUR, (None, None))[1]
        tex = eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
        mean = self.mean(tex) if tex else None
        colour = None
        paint = [eff[h][1] for h in PAINT_SHADER_COLOURS if h in eff and eff[h][0] in (0, 1)]
        if "automotive_paint" in shader.lower() and len(paint) == 2:
            # the paint shader's own two colours (linear; their mean): the base texture is a flat green
            # placeholder there (the NSX's wheels: 0.031 / 0.080 linear, a dark metallic grey)
            colour = tuple(_srgb((paint[0][k] + paint[1][k]) / 2) for k in range(3))
        elif tint or mean:
            colour = tuple(_srgb((tint[k] if tint else 1.0) * (_lin(mean[k]) if mean else 1.0)) for k in range(3))
        return Mat(name, base_path, shader, family_of(base_path, shader), colour, eff)


# car_automotive_paint's two colour parameters (float4, linear) [I: likely the base and the metallic flake
# colours; on the NSX's wheel the spokes 0.031 / 0.080, the lip 0.031 / 0.223, the lug nuts 0.008 / 0.022]
PAINT_SHADER_COLOURS = (0x38B56360, 0xC0CB2820)

TAIL_PARTS = {"taillightL", "taillightR", "glassLTL", "glassRTL", "trunk"}
HEAD_PARTS = {"headlightL", "headlightR", "glassLHL", "glassRHL"}


def _luma(c):
    return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]


def interior_lift(c):
    """FM4's cockpit light is dim and these colours have no texture or sheen: darks are lifted toward 100
    (24 / 48 read as solid black in game), mid and light colours kept."""
    return tuple(int(v if v >= 100 else v + (100 - v) * 0.4) for v in c[:3]) + (255,)


# The digital dash.  FM2023's gauge screen (`digitalgauge`, the cluster's 12 triangles) becomes FM4's
# `digital_gauge`, which shows the car's `digitalgauge\dash_<media>` scene.  The registry's "dash": "own" (the
# default) converts the car's FM2023 page (own_dash, xamldash.py) onto the same 1280 x 720 canvas,
# so the screen keeps FM2023's UVs; "borrowed" takes FM4's Lexus LFA's scene reskinned (a round digital tach with
# speed and gear, like the NSX's own cluster; fallback).  The LFA's screen
# shows the scene's UV window U 0.2046..0.8000, V 0.1090..0.8777 (left to right, top to bottom: its
# digital_gauge subsection) on 0.189 x 0.140 m; FM2023's screen runs the same way over its own UV window
# U 0.192..0.808, V 0.142..0.830 on 0.164 x 0.090 m.  For the borrowed scene the LFA's whole window is fitted
# onto the flatter screen at the LFA's texels per metre (undistorted, the canvas beyond its sides showing).
DASH_SCREEN = "digitalgauge"
MIRRORS = ("mirrorLeft", "mirrorRight", "mirrorMiddle")


def is_dash_screen(mat):
    """The cluster's screen material: `digitalGauge` on the NSX, the Cayman GTS and an analog dash, `digital_gauge` on the 2017
    Alpine A110 (gaugeCluster_a, 56 triangles; its centre console's nav_a has no screen)."""
    return mat.name.lower().replace("_", "") == DASH_SCREEN
# carattribs DriverHandsOffset from the rim's grip midpoint (physics space): y = grip y - HANDS_DY,
# z = HANDS_DZ - grip z (the means over 18 FM4 disc cars; build())
HANDS_DY, HANDS_DZ = 0.399, 0.409
DASH_DONOR = "LEX_LFA_10"
DASH_WINDOW = (0.2046, 0.8000, 0.1090, 0.8777)   # the donor's screen: U, V ranges
DASH_SCREEN_TEXEL = (5, 5, 5, 0)                 # the sheet texel a screen's UV1 points at (the R8's: build_models)
DASH_DONOR_SIZE = (0.189, 0.140)                # metres
DASH_SRC_WINDOW = (0.192, 0.808, 0.142, 0.830)   # FM2023's screen: U, V ranges
DASH_SRC_SIZE = (0.164, 0.090)


# Analog gauges (registry "dash": "analog" and "gauges": a car with no digital page).  A cockpit model's header holds
# 15 gauge records, GAUGE_RECORDS in order, each 9 floats at model block offset GAUGE_BLOCK + 36 i: the pivot
# (vec4), the axis (vec4) and MaxRotation (radians) (fm4\src\game\gauge_axis.cpp).  The needle part
# <prefix>_min is drawn turned by -param x MaxRotation about the true axis through the pivot (right-handed), the
# stored axis being the true one with z negated; <prefix>_mid / _max are the same needle at half and full sweep
# [V: FM4's 250 GTO '64 and Ford GT '05 needles, every gauge: _mid = _min turned by -MaxRotation / 2, _max by
# -MaxRotation].  With the true axis pointing out of the dial at the driver that is clockwise as the driver sees
# it.  FM4 drives only these five (part prefixes from FM4's 309 disc cockpits: tach 242, speed 228, fuel 196,
# boost 28, power 2; the oil / water / volt / GaugeA-F records are never set), so other dials keep their needles
# where the source rests them.  carattribs <Gauges> maps the param to a value through its ticks (Tach: rpm).
GAUGE_RECORDS = ("Speed", "Tach", "Fuel", "Boost", "OilTemp", "OilPressure", "WaterTemp", "Volt",
                 "GaugeA", "GaugeB", "GaugeC", "GaugeD", "GaugeE", "GaugeF", "Power")
GAUGE_PARTS = {"Speed": "speed", "Tach": "tach", "Fuel": "fuel", "Boost": "boost", "Power": "power"}
GAUGE_BLOCK = 0x108
GAUGE_DEFAULT = (0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0)     # FM4's unused record (exterior models: all 15)
NEEDLE_SUFFIXES = ("_min", "_mid", "_max")


def _turn(v, a, s, c):
    """v turned about the unit axis a by the angle whose sine / cosine are s / c (Rodrigues, right-handed)."""
    x = cross(a, v)
    d = dot(a, v) * (1 - c)
    return tuple(v[k] * c + x[k] * s + a[k] * d for k in range(3))


def needle_parts(src, gauges, eye, pieces, report):
    """FM4's moving needles from the source's needle meshes (Source.needles, by bone): per registry gauge
    (GAUGE_RECORDS name: {"bone", "sweep_deg", "ticks"}) the parts <prefix>_min / _mid / _max at 0, half and
    the whole sweep, in the cockpit file; returns {record: (pivot, true axis, sweep radians)}.  The pivot is the
    bone's origin; the axis the bone's local axis across which the needle is thinnest, pointed at the eye.  The
    needle at rest is the source's (FM2023 rests its needles at the scale's start: a tach on 0 rpm, a fuel
    needle on empty).  Materials: FM4's `gauge_needle` over the needle's own colour, alpha 0 (FM4's own
    needle texels: the R8 (252, 251, 252, 0), the Ford GT (178, 178, 178, 0)); a pivot cap (rivet) keeps its
    cockpit material."""
    recs = {}
    for name, g in gauges.items():
        if name not in GAUGE_PARTS:
            raise ConvError(f"registry gauges: FM4 moves no {name!r} needle (only {', '.join(GAUGE_PARTS)})")
        nd = src.needles[g["bone"]]
        piv = nd["pivot"]
        axes = [norm(a) for a in nd["axes"]]
        pts = [p for t in nd["tris"] for p in t.p]
        spread = [max(dot(vsub(p, piv), a) for p in pts) - min(dot(vsub(p, piv), a) for p in pts) for a in axes]
        axis = axes[min(range(3), key=lambda k: spread[k])]
        if dot(axis, vsub(eye, piv)) < 0:
            axis = tuple(-v for v in axis)
        sweep = math.radians(g["sweep_deg"])
        prefix = GAUGE_PARTS[name]
        # "rest_deg": a needle the source rests mid-scale (a fuel needle at about half a tank) is turned back
        # that far (anticlockwise as the driver sees it) to the scale's start before the sweep
        rest = math.radians(g["rest_deg"]) if g.get("rest_deg") else None
        for suf, f in zip(NEEDLE_SUFFIXES, (0.0, 0.5, 1.0)):
            s, c = math.sin(-f * sweep), math.cos(-f * sweep)
            if rest is not None:
                s, c = math.sin(rest - f * sweep), math.cos(rest - f * sweep)
            for i, t in enumerate(nd["tris"]):
                g2 = Tri(tuple(tuple(piv[k] + q[k] for k in range(3)) for q in (_turn(vsub(p, piv), axis, s, c)
                                                                                   for p in t.p)), t.src, t.ao)
                g2.n = [_turn(n, axis, s, c) for n in t.n]
                low = t.src.name.lower()
                if "rivet" in low or "screw" in low:
                    mat, sw = cockpit_material(t.src) or ("metal", (120, 120, 120, 55))
                else:
                    mat, sw = "gauge_needle", tuple(t.src.colour or (230, 230, 230)) + (0,)
                pieces.add(prefix + suf, mat, sw, ("needle", name, suf), [0], g2)
        recs[name] = (piv, axis, sweep)
        tip = max(pts, key=lambda p: dot(vsub(p, piv), vsub(p, piv)))
        report[f"gauge {name}"] = (f"{prefix}_min / _mid / _max from bone {g['bone']} ({len(nd['tris'])} triangles): pivot "
                                   f"{piv[0]:+.4f} {piv[1]:+.4f} {piv[2]:+.4f}, axis {axis[0]:+.4f} {axis[1]:+.4f} "
                                   f"{axis[2]:+.4f} (toward the eye), sweep {g['sweep_deg']} deg clockwise as the driver "
                                   f"sees it, needle {math.dist(tip, piv) * 100:.1f} cm; ticks "
                                   f"{g.get('ticks') or 'none (the param itself)'}")
    return recs


def gauge_block(block, recs):
    """The model block with the 15 gauge records set: recs {record: (pivot, true axis, sweep)}, every other
    record FM4's unused one (the template's own records belong to its own dials)."""
    b = bytearray(block)
    for i, name in enumerate(GAUGE_RECORDS):
        if name in recs:
            p, a, sweep = recs[name]
            vals = (p[0], p[1], p[2], 0.0, a[0], a[1], -a[2], 0.0, sweep)
        else:
            vals = GAUGE_DEFAULT
        struct.pack_into(">9f", b, GAUGE_BLOCK + 36 * i, *vals)
    return bytes(b)


# The cockpit's driver controls: the cockpit model block's vec4s 6-15 (model space, w 0) [V:
# FM4's 250 GTO '64, XJ220, 2000GT, R8, Ford GT, 458, Skyline R32, D-type]: 6 / 8 / 10 the right
# hand's grip on the rim's outer / inner edge / middle, 7 / 9 / 11 the left hand's, all on one
# line from the wheel's centre in the rim's plane (about 20 degrees above level; CarPartPositions
# PartId 9 = the midpoint of 6 and 7 on all eight); 12 the wheel's centre (its pivot), 13 its
# axis (unit, toward the driver); 14 the driver's hip (0.385-0.486 m below and 0.255-0.472 m
# behind the wheel's centre); 15 the gear lever. They follow the wheel's side on every car (the
# right-hand-drive XJ220 / 2000GT / Skyline have them on the right): FM4 seats the driver, turns
# the wheel and picks the shifting hand from them (a right-hand-drive port with a left-hand-drive
# template's: the driver on the left seen from outside, its wheel orbiting the template's
# column). Copied from the template they belong to the template's own wheel.
CONTROL_GRIPS = ((6, 8, 10), (7, 9, 11))          # right hand, left hand: outer, inner, middle

def driver_controls(src, pieces, block, report):
    """The cockpit block with its driver controls set from FM2023's own driver bones and the built steering wheel
    (CONTROL_GRIPS): the spindle bone's origin and axis; the grips in the template's directions on its rim (the
    angle above level in the rim's plane: FM4's hand pose - the R8's 19.4, the '64's 18.8 degrees; FM2023's hand
    anchors differ by car, the NSX's 6 degrees, which would have put its confirmed hands' anchor 4.2 cm lower), at
    the built rim's outer / inner radius along them; the template's hip relative to its wheel centre (x mirrored
    to the other side); anchor_shifter.  Returns (block, the grips' midpoint = PartId 9) or (block unchanged, None)
    without the bones."""
    bones = src.bones()
    need = ("boneSteeringWheelSpindle",)
    # registry "steering_rim_materials": the rim's materials only (a wheel file that carries its paddles: their tips reach
    # past the rim and 5 cm behind it, and the rim's mid-plane was taken there - a donor car's wheel on a port)
    rim_mats = {n.lower() for n in src.entry.get("steering_rim_materials", ())}
    pts = [p for (part, _, _, _), (levels, tris) in pieces.lists.items() if part == "steering_wheel" and 0 in levels
           for t in tris if not rim_mats or t.src.name.lower() in rim_mats for p in t.p]
    if any(n not in bones for n in need) or not pts:
        report["driver controls"] = "the template's (no FM2023 driver bones or steering wheel)"
        return block, None
    centre, rows = bones["boneSteeringWheelSpindle"]
    axis = norm(rows[2])
    if axis[2] < 0:                                         # toward the driver: FM4's front is -z
        axis = tuple(-v for v in axis)
    # the pivot on the rim's own mid-plane along the column, as FM4's cars have it (their
    # rims span -1.2..+1.2 cm about 12: the '64, R8, E-type, 2000GT); FM2023's spindle
    # bone sat 1.9 cm in front of one port's rim, so the grips lay off the rim and the
    # hands closed through it. Moving along the axis leaves the wheel's turn as it was.
    rad = []
    for p in pts:
        d = vsub(p, centre)
        ax_ = dot(d, axis)
        q = vsub(d, tuple(axis[k] * ax_ for k in range(3)))
        rad.append((math.sqrt(dot(q, q)), ax_))
    r_max = max(r for r, _ in rad)
    ring = [a_ for r, a_ in rad if r > 0.9 * r_max]
    mid_ax = (min(ring) + max(ring)) / 2
    centre = tuple(centre[k] + axis[k] * mid_ax for k in range(3))
    v = [None] * 16

    def in_plane(p):
        d = vsub(p, centre)
        return vsub(d, tuple(axis[k] * dot(d, axis) for k in range(3)))

    def frame(a):
        """(side, up) unit vectors of the rim's plane for axis a: side along the car's +x, up toward +y."""
        s = norm((1.0 - a[0] * a[0], -a[0] * a[1], -a[0] * a[2]))
        return s, norm(cross(a, s))
    old = [struct.unpack_from(">3f", block, 16 * i) for i in range(16)]
    t_side, t_up = frame(norm(old[13]))
    side, up = frame(axis)
    angles = []
    for idx, sign in ((CONTROL_GRIPS[0], 1.0), (CONTROL_GRIPS[1], -1.0)):
        g = vsub(old[idx[0]], old[12])
        ang = math.atan2(dot(g, t_up), sign * dot(g, t_side))     # above level, toward the rim's own side
        angles.append(math.degrees(ang))
        d = norm(tuple(sign * math.cos(ang) * side[k] + math.sin(ang) * up[k] for k in range(3)))
        # the rim's ring along d: steering-wheel points within 8 degrees of it, outside 3/4 of the outermost
        near = []
        for p in pts:
            q = in_plane(p)
            r = math.sqrt(dot(q, q))
            if r > 1e-6 and dot(q, d) / r > math.cos(math.radians(8)):
                near.append(r)
        r_out = max(near)
        r_in = min(r for r in near if r > 0.75 * r_out)
        for k, r in zip(idx, (r_out, r_in, (r_out + r_in) / 2)):
            v[k] = tuple(centre[j] + d[j] * r for j in range(3))
    v[12], v[13] = centre, axis
    hip = vsub(old[14], old[12])
    if (old[12][0] < 0) != (centre[0] < 0):
        hip = (-hip[0], hip[1], hip[2])
    v[14] = tuple(centre[k] + hip[k] for k in range(3))
    hip_how = "the template's offset from its wheel"
    if src.hip_from_source and "anchor_butt" in bones:
        # SOURCE_FIRST: the hip from FM2023's own seat point, the skeleton's anchor_butt (every FM2023 skeleton has one; on the
        # V12 hybrid it sat where the hand-tuned hip did, 0.456 m under the wheel centre; its IKAnchorBones.xml offset
        # left out: its axes are not known and it moved that car's 13 cm back).  The template's offset put the hip where
        # the donor's seat is: 7-24 cm from the bone on the ports measured
        v[14], hip_how = bones["anchor_butt"][0], "FM2023's anchor_butt"
    if src.hip_offset:
        # registry hip_offset_m [x, y, z] (model space, -z forward): the driver's hip moved from the template's place (an
        # upright bucket seat closer to the wheel than the template's: the back of FM4's reclined driver showed through
        # the seat back in the chase camera); the body model's butt follows (body_controls), the hands stay on the grips
        v[14] = tuple(v[14][k] + float(src.hip_offset[k]) for k in range(3))
    # the gear lever: FM2023's anchor_shifter; a car without one (the 2017 Alpine A110's dual-clutch box has push
    # buttons and paddles, no lever) takes the template's lever offset from its wheel, as the hip
    if getattr(src, "shifter_anchor", None) is not None:
        # registry "shifter_anchor" [x, y, z] (source car space): the knob of a lever taken from
        # another car (another car's six-speed manual in place of the source's PDK lever,
        # whose skeleton bone is the PDK knob's) - FM4's shift animation reaches for this point
        a = src.shifter_anchor
        v[15], shift_how = (a[0], a[1] + src.dy, -a[2] + src.dz), "registry shifter_anchor"
    elif "anchor_shifter" in bones:
        v[15], shift_how = bones["anchor_shifter"][0], "anchor_shifter"
    else:
        lever = vsub(old[15], old[12])
        if (old[12][0] < 0) != (centre[0] < 0):
            lever = (-lever[0], lever[1], lever[2])
        v[15], shift_how = tuple(centre[k] + lever[k] for k in range(3)), "no anchor_shifter: the template's offset from its wheel"
    b = bytearray(block)
    for i in range(6, 16):
        struct.pack_into(">4f", b, 16 * i, *v[i], 0.0)
    mid = tuple((v[6][k] + v[7][k]) / 2 for k in range(3))
    report["driver controls"] = (
        f"wheel centre {centre[0]:+.4f} {centre[1]:+.4f} {centre[2]:+.4f}, axis {axis[0]:+.3f} {axis[1]:+.3f} "
        f"{axis[2]:+.3f} (boneSteeringWheelSpindle, moved {mid_ax * 100:+.1f} cm along the axis onto the rim's "
        f"mid-plane); grips at the rim's {r_out:.3f} / {r_in:.3f} m, "
        f"{angles[0]:.1f} / {angles[1]:.1f} degrees above level (the template's), midpoint {mid[0]:+.4f} "
        f"{mid[1]:+.4f} {mid[2]:+.4f}; hip {v[14][0]:+.4f} {v[14][1]:+.4f} "
        f"{v[14][2]:+.4f} ({hip_how}{' + registry hip_offset_m' if src.hip_offset else ''}); shifter {v[15][0]:+.4f} "
        f"{v[15][1]:+.4f} {v[15][2]:+.4f} ({shift_how})")
    # the roof over the hip (a report line: the cabin's room for FM4's driver figure, carattribs BodyScale / BodyLean)
    src.headroom = driver_headroom(pieces, v[14])
    return bytes(b), mid


# The driver's headroom: the highest LOD0 point of the car's own body above the hip (within HEADROOM_BOX of it across /
# along, at least HEADROOM_MIN over it), the parts that are not the roof left out (seats, the wheel, mirrors, cage, wings,
# gauges, wheels, bumpers, lamps, side glass, the hood and trunk) [V: the measure of FM4's 310 disc cars, closed cars p10
# 0.83, median 0.93, the lowest 0.686 m; FM4's artists leaned the driver (BodyLean ~0.12, BodyScale ~0.96) in the cabins
# under 0.78]
HEADROOM_SKIP = ("seat", "steering", "mirror", "cage", "wing", "fuel_", "speed_", "tach_", "wheel", "bumper", "exhaust",
                 "headlight", "taillight", "skirt", "glasslhl", "glassrhl", "glasslrtl", "undercarr", "hood", "trunk", "boost")
HEADROOM_BOX, HEADROOM_MIN = (0.12, 0.20), 0.35
HEADROOM_LOW = 0.78


def driver_headroom(pieces, hip):
    """The roof's height over the hip (metres) from the pieces' LOD0 triangles (HEADROOM_SKIP), or None (an open car).
    Vectorised (numpy) over each piece list's corners."""
    import numpy as np
    top = None
    for (part, _, _, _), (levels, tris) in pieces.lists.items():
        if 0 not in levels or not tris or part.lower().startswith(HEADROOM_SKIP):
            continue
        P = np.array([t.p for t in tris], dtype=float).reshape(-1, 3)
        sel = P[(np.abs(P[:, 0] - hip[0]) < HEADROOM_BOX[0]) & (np.abs(P[:, 2] - hip[2]) < HEADROOM_BOX[1])
                & (P[:, 1] > hip[1] + HEADROOM_MIN), 1]
        if len(sel) and (top is None or float(sel.max()) > top):
            top = float(sel.max())
    return None if top is None else top - hip[1]


def body_controls(body, tmpl_cockpit, cockpit, report):
    """The LOD1-5 body model's block with its driver controls (vec4s 0-5: wheel, axis, left / right hand
    anchors, butt, shifter; FM4's CDriverControls sub_828752D0 reads 0-5 there and 6-15 from the
    cockpit's) set from the port's cockpit controls (driver_controls) plus the template's own
    body-to-cockpit offsets (a few cm: the '64, E-type, DB5, R8), mirrored in x when the port drives
    from the other side - the hands then swap (the template's left hand becomes the port's right). FM4
    loads only one hand's shift animation, chosen at load from these (body shifter x + ShifterOffset.x
    < body wheel x: left hand, ShiftStickConsoleLeft; sub_828FA430), and plays the one the cockpit's
    15 / 12 ask for each frame (sub_822E05E0): with the template's LHD body block left on an RHD port,
    load said right and the cockpit left, the left animation was never loaded and no shift played."""
    ot = [struct.unpack_from(">3f", tmpl_cockpit, 16 * i) for i in range(16)]
    ob = [struct.unpack_from(">3f", body, 16 * i) for i in range(6)]
    nc = [struct.unpack_from(">3f", cockpit, 16 * i) for i in range(16)]
    flip = (ot[12][0] < 0) != (nc[12][0] < 0)

    def m(d):
        return (-d[0], d[1], d[2]) if flip else d

    def at(new, d):
        return tuple(new[k] + d[k] for k in range(3))
    v = [at(nc[12], m(vsub(ob[0], ot[12]))),
         norm(at(nc[13], m(vsub(ob[1], ot[13])))),
         at(nc[7], m(vsub(ob[3], ot[6]))) if flip else at(nc[7], vsub(ob[2], ot[7])),
         at(nc[6], m(vsub(ob[2], ot[7]))) if flip else at(nc[6], vsub(ob[3], ot[6])),
         at(nc[14], m(vsub(ob[4], ot[14]))),
         at(nc[15], m(vsub(ob[5], ot[15])))]
    if (v[5][0] < v[0][0]) != (nc[15][0] < nc[12][0]):
        raise ConvError("body and cockpit driver controls pick different shifting hands")
    b = bytearray(body)
    for i in range(6):
        struct.pack_into(">4f", b, 16 * i, *v[i], 0.0)
    report["driver controls (body, LOD1-5)"] = (
        f"wheel {v[0][0]:+.4f} {v[0][1]:+.4f} {v[0][2]:+.4f}, shifter {v[5][0]:+.4f} {v[5][1]:+.4f} {v[5][2]:+.4f}: "
        f"{'left' if v[5][0] < v[0][0] else 'right'}-hand shift, as the cockpit's; the template's body offsets"
        + (" mirrored, hands swapped" if flip else ""))
    return bytes(b)


def gauge_ticks(ca, gauges):
    """carattribs.xml text with its <Gauges> elements set from the registry's ticks ([[param, value], ...];
    none = NumTicks 0, the param itself, as FM4's fuel gauges have it); gauges the car does not move keep
    NumTicks 0."""
    m = re.search(r"<Gauges>(.*?)</Gauges>", ca, re.S)
    if m is None:
        raise ConvError("carattribs.xml has no <Gauges> block")
    ind = re.search(r"\n([ \t]*)<", m.group(1))
    ind = ind.group(1) if ind else "    "
    names = re.findall(r"<(\w+)\s+NumTicks=", m.group(1))
    for n in gauges:
        if n not in names:
            names.append(n)
    lines = []
    for n in names:
        ticks = (gauges.get(n) or {}).get("ticks") or []
        if not ticks:
            lines.append(f'{ind}<{n} NumTicks="0" />')
            continue
        lines.append(f'{ind}<{n} NumTicks="{len(ticks)}">')
        lines += [f'{ind}  <TickMark Param="{p:.6f}" Value="{v:.6f}" />' for p, v in ticks]
        lines.append(f"{ind}</{n}>")
    return ca[:m.start(1)] + "\n" + "\n".join(lines) + "\n" + ind[:-2] + ca[m.end(1):]


def dash_uv(u, v):
    """FM2023's screen UV -> the donor scene's UV (see DASH_WINDOW)."""
    du, dv = DASH_WINDOW[1] - DASH_WINDOW[0], DASH_WINDOW[3] - DASH_WINDOW[2]
    per_m = (du / DASH_DONOR_SIZE[0], dv / DASH_DONOR_SIZE[1])      # the donor's texels per metre
    k = max(du / (DASH_SRC_SIZE[0] * per_m[0]), dv / (DASH_SRC_SIZE[1] * per_m[1]))
    span = (DASH_SRC_SIZE[0] * per_m[0] * k, DASH_SRC_SIZE[1] * per_m[1] * k)
    cu, cv = (DASH_WINDOW[0] + DASH_WINDOW[1]) / 2, (DASH_WINDOW[2] + DASH_WINDOW[3]) / 2
    su = (u - DASH_SRC_WINDOW[0]) / (DASH_SRC_WINDOW[1] - DASH_SRC_WINDOW[0]) - 0.5
    sv = (v - DASH_SRC_WINDOW[2]) / (DASH_SRC_WINDOW[3] - DASH_SRC_WINDOW[2]) - 0.5
    return cu + su * span[0], cv + sv * span[1]


# ----------------------------------------------------------------------------------------------
# Interior decals: FM2023's symbols, labels and dial faces as pictures in the sheet
#
# FM2023's cockpit labels are decal quads over the buttons and panels (`<part>_label_a` meshes), cut out of a
# texture by its alpha [V: acu_nsx_16's interior files]: the car's symbols sheet (Textures\symbols\swatches\
# acu_nsx_16_symbols_basecoloralpha, 1024 square, alpha = the symbols), its embossed-symbol mask
# (..._symbols_embossed_alpha, BC4: SRS AIRBAG, the paddles' + / -, the pedal pads), library pictures (the
# console's NSX logo, rivets, keyhole, seatbelt buckle, capsule / circle patterns), each over UV set 0 within
# 0..1.  FM4's cockpit `badge` is such a decal: FM4's own cars put their cockpit symbols on `badge` quads whose
# texels are alpha 0 round the symbols, and on 25 sampled FM4 cars 0-83 % of those quads' clear texels differ
# strongly in colour from the surface beneath (white over a dark dash, black over a grey one), which would
# show as rectangles unless the material cuts them out [I: strong].  The side dials
# (`gaugeCluster_label_a`, material INT_gauges on gaugeface_ch1) are a base colour plus an emissive picture
# (the temperature H / C and fuel F / E faces): FM4's `gauge_emissive`, as the R8's dial faces.

PARAM_EMISSIVE_TEXTURE = 0x6161E552   # gaugeface: the dial's emissive picture (..._gauges_emissive_...) [I]
PARAM_STICKER_TEXTURE = 0x98265A4C    # livery_sticker: its picture, colour and alpha (the Cayman GTS's calliper) [V]
WHEEL_STICKER_TINT = 0x1F0BBA20       # livery_sticker's own tint on a wheel (the Jesko's spoke lettering: 0.79 linear) [V data; I meaning]
GLASS_TINT = 0x1925D9BF               # glass materials' tint, linear (clear (1, 1, 1); red lamp lenses) [V]
EMISSIVE_TINT = 0x1D6AA640            # lamps' (emitter_ch1) emissive colour, linear (the Emira's tail (0.58, 0, 0), reversing (1, 1, 1)) [V]
LIGHT_CHANNEL = 0x10B89985            # lamps' light channel: 1 the reversing lamp, 69 brake / tail, 71 turn / fog [V: two cars' lamps]
# registry "reverse_lights": false - white lamps among the tail lamps stay tail_light (red), as when the 2016 NSX, the
# 2015 Cayman GTS and the 2021 AMG ONE were frozen (fm4_material)
REVERSE_LIGHTS = True
# registry "unlit_lamp_channels": the light channels whose tail-area lamps never light in FM4 (a rear fog lamp, the turn
# lamps: FM4's own fog and indicator lamps are unlit reflectors, the 458 Italia's fogred / indicator_* in its Horizon
# sibling); unset, every red tail-area lamp is tail_light and lights with the brakes
UNLIT_LAMP_CHANNELS = frozenset()
# registry "lit_tail_glass": true - a tail lamp whose lens is itself lit on the brake channel (a red glass with an emissive
# colour on LIGHT_CHANNEL 69: a fin-type tail lamp whose small emitter sits hidden behind the lens) is FM4's tail_light, so it
# lights with the brakes and at night; unset, such a lens stays detail_glass_red, as on the frozen cars
LIT_TAIL_GLASS = False
# registry "stripe_paint": FM2023 paint-family materials drawn in the paint scheme's second colour (carpaint_secondary.
# materialbin under another material name): on FM4's paint shader with an opaque cell of that colour (STRIPE_RGBA) and no
# livery layout, plus Combo_Colors_Exceptions' stripe colour per factory colour (factory_colours), as FM4's two-tone Veyron
# 16.4 '09 has its second colour where its body texture is opaque.  FM4's `body_2` is not that colour: on it the accents drew
# black (a garage render)
STRIPE_MATERIALS = frozenset()
STRIPE_RGBA = None
# registry "stripe_schemes": {"materials": [...]} - the same opaque cell, but each factory colour its
# own stripe: a paint scheme of ManufacturerColors.bin whose livery slot (channel STRIPE_SLOT_CHANNEL)
# names a paint is offered striped and plain, the rest plain (factory_colours). A mid-engined V8
# coupe's factory stripes (`*Livery_a` meshes on carPaint_secondary) are agate grey on its red, black
# on its yellow, dark grey on its blue; its bronze, grey and white schemes put NoDraw there (no
# stripes). FM4 cannot hide meshes per colour, so a plain colour's stripe is the body's own paint
STRIPE_SLOT_CHANNEL = 0x2
# With stripe_schemes the stripe meshes keep their own place on the
# livery layout and the outside sheet is opaque under them
# (Atlas.opaque), as FM4's own striped cars' body textures
# (nodamageRedStripe) and the Horizon ports' have their stripes: the
# livery render lays the factory colour's StripeColors tint there.
STRIPE_LIVERY = False
# registry stripe_schemes "off_shared": true - other paint faces whose livery UVs fall on the stripes' opaque texels take the
# plain paint cell (build_models).  Unset, they keep the livery layout, as on the earlier cars
STRIPE_OFF_SHARED = False
# Combo_Colors.BaseTexture of a stripe_schemes car's plain colours: a body texture
# without the stripes, as FM4's 1990 Camaro IROC-Z. Their stripes in their own colour
# alone (no texture of their own) left the stripes' outline: the livery is composited
# premultiplied, so its alpha edge darkens a texel or two round the stripe whatever the
# tint. The live texture swap ran a colour behind; fixed in stripe_fix.cpp the same day
STRIPE_PLAIN_TEXTURE = "nodamage_nostripe.tga"
STRIPE_SCHEME_CELL = (128, 128, 128, 255)   # the cell's own colour: every factory colour lays its stripe over it
# registry "paint_stripes": factory stripes with no meshes of their own (a car built from another model, a manual car):
# opaque texels on the outside sheet at the paint's own livery-layout UVs under the stripes' plan (paint_stripe_tris), in
# the colour of colour 1's stripe ("cell": what a car with no StripeColors row shows, AI cars on their own paints), tinted
# per factory colour by StripeColors as FM4's 2010 Shelby GT500 (one white with three stripe colours on one sheet).
# Unset, no such texels
PAINT_STRIPES = None
# registry "stripe_badges_cut": a stripe_schemes or stripe_paint car's StripeColors rows tint every opaque texel
# of the outside sheet too, so its badges baked on the paint shader drew as plain shapes in the stripe colour (the
# striped mid-engine port's wing shields and nose badge in its agate grey). On, its LOD0 badges go on the cut-out
# `badge` as with paint_stripes. Default on for such cars from offer STRIPE_BADGES_FROM_OFFER; the ports before it
# only with the key (earlier ports are kept as they are: the 2020 Corvette's badges keep the tint until it is asked for)
STRIPE_BADGES_CUT = False
STRIPE_BADGES_FROM_OFFER = 3123
# registry "stripe_stickers_cut": true - the livery stickers over the paint (an outside badge baked into the outside sheet:
# e.g. maker's wings on a nose, add_meshes) cut out on `badge` as the stickers off the paint: on a car with StripeColors
# rows their opaque texels took the colour's tint (the wings flat orange on the silver, gone into the green on a plain
# colour).  Unset, such stickers stay on the paint shader, as on the cars converted before it
STRIPE_STICKERS_CUT = False
# registry "paint_band": the band's lettering on the paint shader at one UV inside a stripe ("point"), so it shows the
# factory colour's stripe tint (the livery render tints every opaque texel alike; a separate opaque cell outside the
# livery layout kept the loaded colour through the paint shop's redraw).  The material names drawn so
PAINT_BAND_POINT_MATERIALS = frozenset()
PAINT_BAND_BLACK = None          # the band's black swatch (RGBA): Atlas.late, the grid's last free cell
PAINT_BAND_SHEETS = {}           # registry colours_extra band_texture -> band_rgb: colours' own outside sheets (build_models)
DECAL_RECOLOUR_SHEETS = {}       # registry colours_extra decal_texture -> (decal_rgb, decal_pictures) (build_models)
CARBON_SHEETS = {}               # registry colours_extra carbon_texture -> its entry: bare-carbon colours' own sheets
CARBON_TOW = 1                   # carbon_body_sheet: outside-sheet texels a tow (2.4-4.6 mm on a body; FM4's own tile 2.9 mm)
INTERIOR_DECAL_PARTS = {"interior", "steering_wheel", "seatL", "seatR"}   # FM4 parts whose badges are cockpit labels
# label_ch1's colours (float4, linear) [I, from the NSX's 30 label materials]: LABEL_TINT the symbol colour
# (white on the lit labels, blue 0.17 / 0.50 / 1.0 and red 0.58 / 0 / 0 on the climate bars, green on the nav
# button, orange on the hazard bezel); LABEL_BASE_TINT the colour when LABEL_USE_BASE is 1 (the unlit symbols
# grey 0.117, the embossed ones near-black 0.003-0.027, the paddles' signs 0.328).
LABEL_TINT, LABEL_BASE_TINT, LABEL_USE_BASE = 0x21EC1E4D, 0x44B87FB1, 0x71134963
EMBOSS = 40                    # sRGB levels of the bevel an embossed symbol gets from its mask (FM4 has no
                               # normal map for it; FM2023 draws these from a normal map in the surface's colour)
DECAL_UV_LIMIT = 0.05          # a decal island whose UV0 leaves 0..1 by more repeats its texture: left flat
# (registry "decal_uv_limit": the car's own, for a picture mapped past its edges onto clear
# margins: the front-engine GT's headrest horses, u -0.10..1.09, drew as flat squares)
PAINT_BADGE_GAP = 0.004        # m: a badge plate with every corner this close to the paint lies on it (sticker_shading)
# (An outside label's (outside_label) quads reach past its picture, which is clear at its edges: the 2023 Lotus Emira's
# "FIRST EDITION" plates u -0.09..1.01 (-0.38 at LOD1-3), v -0.11..1.20; its headlamp "EMIRA" u -0.6..1.36.  bake_decals
# cuts them to the picture first, clip_to_picture.)
# Texels per metre a decal keeps at most (a crop is halved until it is under): a 4K view (3840 pixels, 70
# degrees across) of the dash 0.7 m away draws about 3,900 pixels per metre.  FM2023's pictures run far over
# on small parts (the dash keyhole: a 1024 picture on 1 cm, 100,000 per metre; the rivets 40,000).
DECAL_MAX_DENSITY = 4096.0
DECAL_MAX_SIDE = 512           # texels a side of one decal crop at most
DECAL_MERGE_FIT = 1000         # a merged crop wider or taller than this (in sheet texels) is merged again in pieces
# Outside badges share the outside sheet with the livery layout, which leaves little room (one port's
# nose badge at 4096 per metre needed 116 x 244 texels and found none): 1024 per metre, still about 3 x
# the paint's (260 on the NSX), FM4's sheet at 2048. Registry "badge_density": the car's own, where its
# outside sheet has the room (the 2023 Lotus Emira's 15 cm "EMIRA FIRST EDITION" plates, a 2048 x 512
# picture: 128 x 32 texels at 1024 per metre, the small line 4 texels tall, a close shot at 5160 x 2160).
BADGE_DENSITY = 1024.0
BADGE_MAX_DENSITY = BADGE_DENSITY
# Registry "badge_max_side": texels a side of one outside badge crop with a LOD0 mesh at most
# (DECAL_MAX_SIDE unset). A long door script from a 2048 x 256 picture (0.9 m on the door) was halved
# to 512 texels by DECAL_MAX_SIDE alone, 563 texels per metre: its edges blocky close up. 1024 keeps
# it 2x; the outside sheet is 2048 wide, so a picture of the sheet's whole width cannot fit. (FM4's
# `badge` both alpha-tests at 16 / 255 and blends by the alpha: SRC_ALPHA / INV_SRC_ALPHA,
# RB_BLENDCONTROL 0x01060706, the F10s' badge draws. The picture's own alpha is its anti-aliasing:
# lowering it, as a short-lived remap did, drew the letters and crests translucent over the paint)
BADGE_MAX_SIDE = DECAL_MAX_SIDE
# Registry stripe_schemes "overlays": false - the stripe meshes (separate overlays a little over
# the panels) left out of the model once they have marked the sheet's stripe texels: the panels'
# livery UVs map the same texels (a door / fender car's overlays: median 0.1 texel apart), so
# the panels draw the stripes. The overlays' corners took the shading of the nearest paint
# triangle, at an arch or a shut line a wall facing up to 87 degrees away, and their few large
# triangles spread it: dark streaks and a lighter box along the stripes. Unset, drawn as before
STRIPE_OVERLAYS = True
# Registry "brake_ink_box": a calliper's lettering painted in its tint (badge_picture's ink) from the part of the mask the
# badge's UVs use (its box), as the alpha is read; unset, the whole mask (the cars built before)
BRAKE_INK_BOX = False
# Registry "decal_density" {FM4 part: texels per metre}: a cockpit part's decals kept denser than DECAL_MAX_DENSITY (the
# V12 hypercar's steering-wheel hub lettering, 2.3 x 1.1 cm from a 1024 sheet: halved to 2,300 per metre its letters were
# 9 texels tall); unset, every part at DECAL_MAX_DENSITY
DECAL_PART_DENSITY = {}
# Registry "badge_texture_density" {picture name: texels per metre}: an outside LOD0 badge whose picture (its base texture,
# a library_textures name or a game path, lower case) is named here kept at that density instead of BADGE_MAX_DENSITY (a
# 4 cm bonnet shield whose lattice is cut out by its picture's alpha: 21 texels across at 1,024 a metre filled its holes;
# a car-wide badge_density found no room in a full outside sheet); unset, every badge as before
BADGE_TEXTURE_DENSITY = {}


def decal_kind(mat):
    """'gauge' (a dial face: base colour plus an emissive picture), 'label' (a decal cut out by its alpha:
    FM2023's label / screw / detail materials with a real picture or mask), or None."""
    eff, b = mat.eff, mat.base.lower()

    def tex(h):
        v = eff.get(h, (None, None))
        return (v[1] or "").lower() if v[0] == 6 else ""
    if tex(PARAM_EMISSIVE_TEXTURE) and tex(modelbin.PARAM_BASE_TEXTURE):
        return "gauge"
    if TILE_PATTERNS and tile_pattern(mat):
        return None                                  # a repeating pattern: bake_tiles
    if any(k in b for k in ("\\label\\", "\\detail\\screw", "\\detail\\detail_ch1", "\\detail\\detail_metallic")):
        base, mask = tex(modelbin.PARAM_BASE_TEXTURE), tex(PARAM_ALPHA_TEXTURE)
        if (base and "flat_texture" not in base) or (mask and "flat_texture" not in mask):
            return "label"
    return None


# Registry "tile_patterns": true - a `detail\` material whose alpha mask repeats more than once per UV unit
# (PARAM_UV_SCALE) is a pattern, cut out repeat by repeat (bake_tiles, as the stitches), not a decal drawn once: the
# V12 hypercar's dash-top tweeter grilles (detail_metallic_ch1, circles_perforated_001's mask 15 times across a 10 cm
# disc) drew as a few big dots; unset, such
# masks stay decals, as on the frozen cars
TILE_PATTERNS = False


def tile_pattern(mat):
    """True for a repeating `detail\\` pattern (see TILE_PATTERNS)."""
    if mat.family == "grille" or "\\detail\\" not in mat.base.lower() or "\\detail\\screw" in mat.base.lower():
        return False
    mask = mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))
    if mask[0] != 6 or not mask[1] or "flat_texture" in mask[1].lower():
        return False
    return any(mat.eff.get(h, (None,))[0] == 2 and mat.eff[h][1] > 1.5 for h in PARAM_UV_SCALE)


# An outside decal cut out of its quad by an alpha mask that keeps less than this share of the quad: FM4
# draws such a quad whole, so FM2023's thin outline became a solid square.  The 2016 NSX's parking sensors are rings
# (`detail_metallic_ch1`, circle_089_alpha: 8 % of each 2 cm quad, (228, 221, 221)) on the bumpers' LOD1-4 only, where
# LOD0 models them (a black frame ring round a body-coloured face); drawn whole they were four white squares on the
# rear bumper at CAR DETAIL's default.  Such meshes are left out at LOD1-5 (outside_clear_decal):
# on the FM2023 ports only the NSX's front and rear sensors and a dark trunk rivet (18 %); the next lowest, a car's hood
# rivets, keep 44 %.
CLEAR_DECAL_MAX = 0.25
CLEAR_DECAL_SAMPLES = 6              # barycentric steps a triangle side (28 points a triangle)


def decal_coverage(tex, mat, uv_tris):
    """The share of a decal mesh's UV0 triangles its alpha mask keeps (red over 127), or None (no mask picture)."""
    mask = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
    if mask is None:
        return None
    w, h, px = mask
    kept = total = 0
    n = CLEAR_DECAL_SAMPLES
    for q in uv_tris:
        for a in range(n + 1):
            for b in range(n + 1 - a):
                fa, fb = a / n, b / n
                u = q[0][0] + fa * (q[1][0] - q[0][0]) + fb * (q[2][0] - q[0][0])
                v = q[0][1] + fa * (q[1][1] - q[0][1]) + fb * (q[2][1] - q[0][1])
                x, y = min(w - 1, int(u % 1.0 * w)), min(h - 1, int(v % 1.0 * h))
                total += 1
                kept += px[(y * w + x) * 4] > 127
    return kept / total if total else None


def outside_clear_decal(tex, mat, md, mesh):
    """The share kept (decal_coverage) when an outside mesh of LOD1-5 only is an FM2023 detail decal cut out by its mask
    that keeps under CLEAR_DECAL_MAX of it (FM4 would draw the whole quad), else None.  Labels (outside_label), badges and
    stickers are baked into the sheet instead."""
    if "0" in mesh["levels"] or decal_kind(mat) != "label" or "\\label\\" in mat.base.lower() or badge_decal(mat):
        return None
    uvs = md.triangle_uvs(mesh, 0)
    if uvs is None:
        return None
    kept = decal_coverage(tex, mat, list(uvs))
    return kept if kept is not None and kept < CLEAR_DECAL_MAX else None


def outside_detail(mat):
    """True for an FM2023 cut-out detail with a picture or mask (decal_kind "label": `detail\\screw*`, `detail\\detail_*`)
    that is no `label\\` (outside_label) and no badge (badge_decal): the screws, rivets and lock pictures over the outside
    panels.  Registry outside_details bakes them as outside decals (Source.load)."""
    return decal_kind(mat) == "label" and "\\label\\" not in mat.base.lower() and not badge_decal(mat)


def one_picture(md, mesh):
    """True when each UV0 triangle of a mesh lies within one repeat of its picture (the tile of its centre, a hundredth of
    slack): a decal placed once, not a pattern repeated over a surface (the AMG ONE's engine-bay ridges), which baking would
    cut to one repeat."""
    uvs = md.triangle_uvs(mesh, 0)
    if uvs is None:
        return False
    for q in uvs:
        fu, fv = math.floor(sum(c[0] for c in q) / 3), math.floor(sum(c[1] for c in q) / 3)
        if any(not (-0.01 <= c[0] - fu <= 1.01 and -0.01 <= c[1] - fv <= 1.01) for c in q):
            return False
    return True


def badge_decal(mat):
    """An FM2023 outside badge with a picture (`badge\\mfr_badge_ch1`: a maker's emblem, a base colour +
    alpha mask): baked into the outside sheet with its alpha, on FM4's paint shader (bake_decals: the
    car's paint where the picture is cut away). Drawn flat it was the picture's mean colour, a plain gold
    plate. A badge without a base picture but with an alpha mask is lettering cut out of its tint (the
    2015 Cayman GTS's black "GTS" on the doors, caymangts_001_alpha: drawn flat it was a black rectangle)."""
    def pic(h):
        v = (mat.eff.get(h, (None, ""))[1] or "").lower()
        return bool(v) and "flat_texture" not in v
    return ("\\badge\\" in mat.base.lower() and (pic(modelbin.PARAM_BASE_TEXTURE) or pic(PARAM_ALPHA_TEXTURE))
            or livery_sticker(mat))


def outside_label(mat):
    """True for an FM2023 `label\\` material with its own picture (decal_kind "label").  Inside the car these are cockpit
    labels; on the outside of the 2023 Lotus Emira they are its badges: the Lotus roundel on the nose (bumperFEmblem_a,
    label_metallic_ch1 with lot_badge_040), "FIRST EDITION" on the sail panels behind the side windows (body_a's `badge`,
    emira_first_edition_001), "EMIRA" in the headlamps (alpha only).  Drawn flat the roundel was a black disc and the
    sail-panel badges did not show.  Source.load marks them (Mat.outside) on the outside part
    files; bake_decals bakes them as outside badges at every level, as livery stickers."""
    return decal_kind(mat) == "label" and "\\label\\" in mat.base.lower()


def livery_sticker(mat):
    """True for an FM2023 `carpaint_default\\livery_sticker` with its own picture (PARAM_STICKER_TEXTURE: colour and
    alpha).  The 2021 AMG ONE's markings are such stickers on their own meshes over the panels (`*Livery_a`: the star on
    the nose, "E PERFORMANCE" low on the doors, the AMG lettering in the lower front grille, livery_002's picture);
    baked as outside badges (bake_decals).  Drawn flat they were one cell of the sticker's mean colour."""
    v = mat.eff.get(PARAM_STICKER_TEXTURE, (None, None))
    return ("\\livery_sticker" in mat.base.lower() and v[0] == 6 and bool(v[1]) and "flat_texture" not in v[1].lower()
            and not unset_sticker(mat))


def unset_sticker(mat):
    """True for a livery sticker whose slot still holds FM2023's placeholder (defaultshaderb_diff, a Forza logo on wood:
    the 2021 AMG ONE's 90 x 1 cm strip on the lower grille, bumperF_a's metal_satin).  Not a marking: left out."""
    v = mat.eff.get(PARAM_STICKER_TEXTURE, (None, None))
    return ("\\livery_sticker" in mat.base.lower() and v[0] == 6 and bool(v[1])
            and "defaultshader" in v[1].lower())


def label_tint(eff):
    """The decal's colour (linear RGB) from its parameters (see LABEL_TINT)."""
    if eff.get(LABEL_USE_BASE, (0, 0))[1] == 1 and eff.get(LABEL_BASE_TINT, (None,))[0] in (0, 1):
        return tuple(eff[LABEL_BASE_TINT][1][:3])
    for h in (LABEL_TINT, modelbin.PARAM_COLOUR):
        if eff.get(h, (None,))[0] in (0, 1):
            return tuple(eff[h][1][:3])
    return (1.0, 1.0, 1.0)


# Registry "parts_from" (Source.load): the other FM2023 cars whose part files a car takes, {car folder name: zip path}, so
# their own textures (a door card's symbols) are read from their zips; empty for every other car
EXTRA_CAR_ZIPS = {}


class TexCache:
    """Full-size RGBA of FM2023 textures by game path, the car's own (in its zip) or the shared library's;
    a library `flat_texture_*` as its mean colour."""

    def __init__(self, lib, car_zip):
        from fzip import FZip
        self.lib = lib
        self.z = FZip(car_zip)
        self.car = {i.filename.lower(): i for i in self.z.infos()}
        self.got = {}
        self.others = {}                 # EXTRA_CAR_ZIPS opened: car folder -> (FZip, {name: info})

    def close(self):
        self.z.close()
        for z, _ in self.others.values():
            z.close()

    def _car_zip(self, head):
        """(FZip, {name: info}) holding the textures of the car folder `head`: a parts_from car's own zip, else this car's."""
        if head not in EXTRA_CAR_ZIPS:
            return self.z, self.car
        if head not in self.others:
            from fzip import FZip
            z = FZip(EXTRA_CAR_ZIPS[head])
            self.others[head] = (z, {i.filename.lower(): i for i in z.infos()})
        return self.others[head]

    def flat(self, game_path):
        """Mean RGBA of a flat library texture, or None."""
        if game_path and "flat_texture" in game_path.lower():
            return self.lib.mean(game_path)
        return None

    def get(self, game_path):
        """(w, h, RGBA bytes) of a picture texture, or None (none, flat, or not found)."""
        if not game_path or "flat_texture" in game_path.lower():
            return None
        key = game_path.lower()
        if key not in self.got and key.startswith(DIAL_FACE_TAG):
            self.got[key] = dial_face_picture(self.get(game_path[len(DIAL_FACE_TAG):]))
        if key not in self.got and key.startswith(DIAL_DARK_TAG):
            src = self.get(game_path[len(DIAL_DARK_TAG):])
            self.got[key] = (src[0], src[1], bytes(len(src[2]))) if src else None
        if key not in self.got and key in getattr(self.lib, "virtual", {}):
            # a picture the library composed (an FM7 badge in the FM2023 form: fm7src.badge_lerp_picture)
            self.got[key] = self.lib.virtual[key]
        if key not in self.got:
            rel = key.split("\\cars\\", 1)[-1]
            head, _, rest = rel.partition("\\")
            if head == "_library":
                info = self.lib.tinfo.get(key.split("textures\\", 1)[-1].replace("\\", "/"))
                data = self.lib.tz.read(info) if info else None
            else:
                z, names = self._car_zip(head)
                info = names.get(rest.replace("\\", "/"))
                data = z.read(info) if info else None
            self.got[key] = modelbin.swatch_rgba(data, 0) if data else None
        return self.got[key]


# Registry "dial_faces": {"face": [r, g, b], "regions": [{"box": [u0, v0, u1, v1], "face": [r, g, b], "ink": [r, g, b]}]} -
# the dial faces drawn from the gauge sheet's emissive picture alone, not over FM2023's base colour sheet (a car whose base
# sheet colours its faces where the real car's are black or grey).  Per texel, with E the emissive and a its brightest
# channel / 255: the face colour x (1 - a) + E; inside a region with "ink", the emissive's white marks (every channel
# over half the brightest) take the ink colour instead: face x (1 - a) + ink x a (dark numerals on a light face).  Boxes in
# sheet fractions, the first region holding a texel wins.  Unset, the faces are base + emissive, as on the frozen cars.
# {"base_only": true} instead: the base colour sheet alone (decal_style), no emissive
DIAL_FACES = None
DIAL_FACE_TAG = "dialface:"
DIAL_DARK_TAG = "dialdark:"


def dial_face_picture(src):
    """(w, h, RGBA bytes): the dial sheet DIAL_FACES describes, from the emissive picture src (w, h, RGBA bytes)."""
    if not src:
        return None
    import numpy as np
    w, h, px = src
    e = np.frombuffer(bytes(px), np.uint8).reshape(h, w, 4)[:, :, :3].astype(np.float64)
    # "erase": [[u0, v0, u1, v1]] the emissive picture cleared there, "moves": [{"box":
    # [u0, v0, u1, v1], "du": u, "dv": v}] its marks in the box moved (taken before the
    # erasing; the source's model logo cut to the shorter name, re-centred over the hub)
    def px_box(b):
        return (int(round(b[1] * h)), int(round(b[3] * h)), int(round(b[0] * w)), int(round(b[2] * w)))
    taken = []
    for mv in DIAL_FACES.get("moves", ()):
        y0, y1, x0, x1 = px_box(mv["box"])
        taken.append((e[y0:y1, x0:x1].copy(), y0 + int(round(mv.get("dv", 0.0) * h)), x0 + int(round(mv["du"] * w))))
    for b in [mv["box"] for mv in DIAL_FACES.get("moves", ())] + list(DIAL_FACES.get("erase", ())):
        y0, y1, x0, x1 = px_box(b)
        e[y0:y1, x0:x1] = 0.0
    for pic, y0, x0 in taken:
        e[y0:y0 + pic.shape[0], x0:x0 + pic.shape[1]] = np.maximum(e[y0:y0 + pic.shape[0], x0:x0 + pic.shape[1]], pic)
    hi, lo = e.max(axis=2), e.min(axis=2)
    a = (hi / 255.0)[:, :, None]
    face = np.empty((h, w, 3)); face[:] = DIAL_FACES.get("face", (0, 0, 0))
    ink = np.full((h, w), False)
    ink_rgb = np.zeros((h, w, 3))
    done = np.full((h, w), False)
    ys, xs = np.mgrid[0:h, 0:w]
    for r in DIAL_FACES.get("regions", []):
        u0, v0, u1, v1 = r["box"]
        m = (xs >= u0 * w) & (xs < u1 * w) & (ys >= v0 * h) & (ys < v1 * h) & ~done
        face[m] = r.get("face", DIAL_FACES.get("face", (0, 0, 0)))
        if r.get("ink"):
            # "ink_all": every mark takes the ink, its coloured ones too (a manual car's pale green dials, where the RS sheet
            # has orange ticks); else only the white ones
            white = m & (hi > 0) & ((lo > 0.5 * hi) | bool(r.get("ink_all")))
            ink |= white
            ink_rgb[white] = r["ink"]
        done |= m
    out = np.where(ink[:, :, None], face * (1 - a) + ink_rgb * a, face * (1 - a) + e)
    # "stamps": [{"file": a PNG under data\ (its alpha, else its brightness, the coverage), "box": [u0, v0, u1, v1] (where it
    # is stretched), "rgb": [r, g, b]}] drawn over the inked faces last (a manual car's model name over the tach's hub and its
    # orange arc before the red line); unset, nothing drawn
    for st in DIAL_FACES.get("stamps", ()):
        sw_, sh_, spx = xds.read_png(DATA / st["file"])[:3]
        s = np.frombuffer(bytes(spx), np.uint8).reshape(sh_, sw_, 4).astype(np.float64)
        cov = s[:, :, 3] if s[:, :, 3].min() < 255 else s[:, :, :3].max(axis=2)
        y0, y1, x0, x1 = px_box(st["box"])
        # nearest sample of the stamp over the box's texels
        yy = np.minimum(sh_ - 1, ((np.arange(y1 - y0) + 0.5) * sh_ / (y1 - y0)).astype(int))
        xx = np.minimum(sw_ - 1, ((np.arange(x1 - x0) + 0.5) * sw_ / (x1 - x0)).astype(int))
        c = (cov[yy][:, xx] / 255.0)[:, :, None]
        out[y0:y1, x0:x1] = out[y0:y1, x0:x1] * (1 - c) + np.array(st["rgb"], np.float64) * c
    rgba = np.dstack([np.clip(np.rint(out), 0, 255).astype(np.uint8), np.full((h, w), 255, np.uint8)])
    return w, h, rgba.tobytes()


def decal_style(mat, kind):
    """The hashable recipe of a decal's picture: (kind, base, mask, emissive game paths, tint, embossed)."""
    eff = mat.eff

    def tex(h):
        v = eff.get(h, (None, None))
        return v[1] if v[0] == 6 else None
    base, mask = tex(modelbin.PARAM_BASE_TEXTURE), tex(PARAM_ALPHA_TEXTURE)
    if livery_sticker(mat):
        base = tex(PARAM_STICKER_TEXTURE)            # the sticker's picture (colour and alpha)
    if kind == "gauge":
        emis = tex(PARAM_EMISSIVE_TEXTURE)
        if DIAL_FACES and emis and DIAL_FACES.get("base_only"):
            # registry dial_faces {"base_only": true}: FM2023's base colour sheet alone (a printed face, dark numerals on a
            # light dial, that base + emissive washed out: white numerals added over it), the emissive picture black
            return ("gauge", base, None, DIAL_DARK_TAG + emis, (1.0, 1.0, 1.0), False)
        if DIAL_FACES and emis:
            # registry dial_faces: the dial drawn from its emissive picture over the configured faces (dial_face_picture),
            # with a black emissive so the bake's base + emissive is that picture alone
            return ("gauge", DIAL_FACE_TAG + emis, None, DIAL_DARK_TAG + emis, (1.0, 1.0, 1.0), False)
        return ("gauge", base, None, emis, (1.0, 1.0, 1.0), False)
    flat_base = not base or "flat_texture" in base.lower()
    # embossed: the shape is only in the mask (flat base); FM2023 raises it with a normal map
    emboss = flat_base and bool(mask) and "flat_texture" not in mask.lower()
    return ("label", base, mask, None, tuple(round(v, 5) for v in label_tint(eff)), emboss)


def decal_size(tex, style):
    """(w, h) texels of a style's picture texture (its base, else mask, else emissive), or None."""
    for p in (style[1], style[2], style[3]):
        got = tex.get(p)
        if got:
            return got[0], got[1]
    return None


def decal_pixels(tex, style, rect, f=1):
    """(w, h, RGBA bytes) of the texels rect = (x0, y0, x1, y1) of a decal style's picture, reduced f times
    (each texel the mean of up to 4 x 4 samples spread over its f x f source texels; the emboss bevel is taken
    f texels wide, so it keeps its width in the reduced picture)."""
    kind, base_p, mask_p, emis_p, tint, emboss = style
    tw, th = decal_size(tex, style)
    x0, y0, x1, y1 = rect
    w, h = -(-(x1 - x0) // f), -(-(y1 - y0) // f)
    nat = _newer_native()
    if nat:
        # the same loop in C (newer_native.decal_pixels) over texel_rgba's samplers and tables
        def spec(path):
            got = tex.get(path) if path else None
            if got is not None:
                return got[2], got[0], got[1], None
            flat = tex.flat(path) if path else None
            return None, 0, 0, tuple(int(round(v)) for v in flat) if flat else (255, 255, 255, 255)
        lut = [_srgb(tint[k] * _lin(v)) for k in range(3) for v in range(256)] if kind != "gauge" else [0] * 768
        out = nat.decal_pixels(kind, spec(base_p), spec(mask_p) if mask_p else (None, 0, 0, (255, 255, 255, 255)),
                               spec(emis_p) if kind == "gauge" else (None, 0, 0, (255, 255, 255, 255)), lut, emboss,
                               tw, th, x0, y0, w, h, f)
        if out is not None:
            if nat.CHECK:
                nat.check("decal_pixels", out, _decal_pixels_py(tex, style, rect, f)[2])
            return w, h, out
    return _decal_pixels_py(tex, style, rect, f)


def _decal_pixels_py(tex, style, rect, f=1):
    """decal_pixels in Python (the reference)."""
    kind, base_p, mask_p, emis_p, tint, emboss = style
    tw, th = decal_size(tex, style)
    x0, y0, x1, y1 = rect
    w, h = -(-(x1 - x0) // f), -(-(y1 - y0) // f)
    n = min(f, 4)
    offs = [int((k + 0.5) * f / n) for k in range(n)]
    one = texel_rgba(tex, style, tw, th)
    out = bytearray(w * h * 4)
    for j in range(h):
        for i in range(w):
            acc = [0, 0, 0, 0]
            for dy in offs:
                for dx in offs:
                    c = one(x0 + i * f + dx, y0 + j * f + dy, f)
                    for k in range(4):
                        acc[k] += c[k]
            o = (j * w + i) * 4
            out[o:o + 4] = bytes(round(v / (n * n)) for v in acc)
    return w, h, out


def texel_rgba(tex, style, tw, th):
    """A function (x, y, bevel width) -> RGBA of one texel of a decal style's picture."""
    kind, base_p, mask_p, emis_p, tint, emboss = style

    def sampler(path):
        got = tex.get(path)
        if got is None:
            flat = tex.flat(path)
            c = tuple(int(round(v)) for v in flat) if flat else (255, 255, 255, 255)
            return lambda x, y: c
        sw_, sh_, px = got

        def at(x, y):
            x = min(tw - 1, max(0, x)) * sw_ // tw
            y = min(th - 1, max(0, y)) * sh_ // th
            o = (y * sw_ + x) * 4
            return px[o], px[o + 1], px[o + 2], px[o + 3]
        return at
    base = sampler(base_p)
    if kind == "gauge":
        emis = sampler(emis_p)

        def gauge(x, y, f):
            b, e = base(x, y), emis(x, y)
            return min(255, b[0] + e[0]), min(255, b[1] + e[1]), min(255, b[2] + e[2]), 255
        return gauge
    mask = sampler(mask_p) if mask_p else (lambda x, y: (255, 255, 255, 255))
    lut = [[_srgb(tint[k] * _lin(v)) for v in range(256)] for k in range(3)]
    if kind == "perforated":
        # the leather's colour, the holes (alpha 0 in FM2023's picture) dark; alpha 0 as FM4's cockpit leather
        # texels have it (cockpit_material)
        def perforated(x, y, f):
            b = base(x, y)
            a = b[3] / 255.0
            return tuple(round(lut[k][b[k]] * a + HOLE_DARK[k] * (1 - a)) for k in range(3)) + (0,)
        return perforated

    def alpha(x, y):
        return mask(x, y)[0] * base(x, y)[3] // 255

    def label(x, y, f):
        b = base(x, y)
        rgb = [lut[k][b[k]] for k in range(3)]
        if emboss:
            d = (alpha(x - f, y - f) - alpha(x + f, y + f)) / 255.0
            rgb = [min(255, max(0, round(c + EMBOSS * d))) for c in rgb]
        return rgb[0], rgb[1], rgb[2], alpha(x, y)
    return label


def _islands(tris):
    """Lists of triangle indices joined by shared UV0 corners."""
    parent = list(range(len(tris)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    first = {}
    for i, t in enumerate(tris):
        for q in t.uv0:
            k = (round(q[0], 5), round(q[1], 5))
            j = first.setdefault(k, i)
            ri, rj = find(i), find(j)
            if ri != rj:
                parent[ri] = rj
    groups = defaultdict(list)
    for i in range(len(tris)):
        groups[find(i)].append(i)
    return list(groups.values())


def _merge_rects(rects, gap=4, cap=None):
    """Union overlapping (or within `gap` texels) rectangles (x0, y0, x1, y1) until none touch; with `cap`, only
    unions no wider or taller than `cap` texels (rectangles left apart may then overlap)."""
    rects = list(rects)
    changed = True
    while changed:
        changed = False
        out = []
        for r in rects:
            for k, o in enumerate(out):
                if r[0] <= o[2] + gap and o[0] <= r[2] + gap and r[1] <= o[3] + gap and o[1] <= r[3] + gap:
                    u = (min(r[0], o[0]), min(r[1], o[1]), max(r[2], o[2]), max(r[3], o[3]))
                    if cap is not None and max(u[2] - u[0], u[3] - u[1]) > cap:
                        continue
                    out[k] = u
                    changed = True
                    break
            else:
                out.append(r)
        rects = out
    return rects


def clip_to_picture(tris):
    """[Tri] of tris cut to their picture (UV0 within 0..1), the parts outside dropped: an outside label's quads reach
    past a picture that is clear at its edges (outside_label). Clamping their corners onto the picture's
    edge bent the picture across the whole triangle (the 2023 Lotus Emira's left "FIRST EDITION" plate,
    u from -0.04: a kink in its E). Positions, normals, AO and UV0 are interpolated along the cut edges."""
    out = []
    for t in tris:
        out += clip_uv(t, ((0, 0.0, 1), (0, 1.0, -1), (1, 0.0, 1), (1, 1.0, -1)))
    return out


def clip_uv(t, planes, src=None):
    """[Tri] of the part of Tri t whose UV0 lies on the kept side of each plane (axis, edge, sign): sign * (uv[axis] -
    edge) >= 0; positions, normals, AO and UV0 interpolated along the cut edges, the piece fanned into triangles of
    material src (default t's)."""
    poly = [(t.p[i], t.n[i] if t.n else None, t.ao[i] if t.ao else None, t.uv0[i]) for i in range(3)]
    for axis, edge, sign in planes:
        nxt = []
        for a, b in zip(poly, poly[1:] + poly[:1]):
            ia, ib = sign * (a[3][axis] - edge) >= 0, sign * (b[3][axis] - edge) >= 0
            if ia:
                nxt.append(a)
            if ia != ib:
                s = (edge - a[3][axis]) / (b[3][axis] - a[3][axis])

                def lerp(x, y, s=s):
                    return tuple(x[k] + (y[k] - x[k]) * s for k in range(len(x)))
                nxt.append((lerp(a[0], b[0]), norm(lerp(a[1], b[1])) if a[1] and b[1] else None,
                            a[2] + (b[2] - a[2]) * s if a[2] is not None else None, lerp(a[3], b[3])))
        poly = nxt
        if len(poly) < 3:
            return []
    out = []
    for k in range(1, len(poly) - 1):
        c = (poly[0], poly[k], poly[k + 1])
        g = Tri(tuple(v[0] for v in c), src or t.src, tuple(v[2] for v in c) if t.ao else None)
        if g.fn is None:
            continue
        g.n = [v[1] or g.fn for v in c] if t.n else None
        g.uv0 = tuple(v[3] for v in c)
        out.append(g)
    return out


def split_u(tris, edges):
    """[(k, [Tri])] of tris cut at UV0 u = edges[1..-2] (edges ascending, edges[0] .. edges[-1] the whole range): column k
    holds the parts between edges[k] and edges[k + 1] (clip_uv: positions, normals, AO and UV0 interpolated); empty
    columns left out."""
    out = []
    for k in range(len(edges) - 1):
        lo, hi = edges[k], edges[k + 1]
        planes = (() if k == 0 else ((0, lo, 1),)) + (() if k == len(edges) - 2 else ((0, hi, -1),))
        got = []
        for t in tris:
            us = [q[0] for q in t.uv0]
            if (k and max(us) <= lo) or (k < len(edges) - 2 and min(us) >= hi):
                continue
            got += clip_uv(t, planes) if planes else [t]
        if got:
            out.append((k, got))
    return out


def is_defroster(mat):
    """FM2023's rear-window heater (`defrostlines`, a label on the rear glass), by its instance's name or its base material
    (`_fmnext\\detail\\defrostlines_ch1`: one car's instance is named `metal_anodized`, which drew as a copper panel)."""
    return mat.family == "label" and ("defros" in mat.name.lower() or "defrostlines" in (mat.base or "").lower())


DEFROST_ROW = 0.05             # a picture row covered more than this, on average, is part of a wire
DEFROST_EVEN = 0.1             # a wire's rows vary across the picture at most this much (horizontal wires only)


def defrost_bands(tex, mat):
    """[(v0, v1)] of the heater wires within one repeat of FM2023's defroster picture (its alpha texture's red, as
    texel_rgba's mask), each band as wide as its rows' coverage summed (the 2023 Lotus Emira's defrostlines_001_alpha,
    128 x 64: one wire, rows 23-28, centre 0.406, 0.08 of a repeat).  Wires across the picture only."""
    v = mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))
    got = tex.get(v[1]) if v[0] == 6 else None
    if got is None:
        raise ConvError(f"defroster {mat.name}: no wire picture ({v[1]})")
    w, h, px = got
    rows = []
    for y in range(h):
        c = [px[(y * w + x) * 4] / 255.0 for x in range(w)]
        mean = sum(c) / w
        if mean > DEFROST_ROW and max(c) - min(c) > DEFROST_EVEN:
            raise ConvError(f"defroster {mat.name}: row {y} of its picture is not an even wire (vertical wires?)")
        rows.append(mean if mean > DEFROST_ROW else 0.0)
    if rows[0] and rows[-1]:
        raise ConvError(f"defroster {mat.name}: a wire across the picture's top and bottom edges")
    bands, y = [], 0
    while y < h:
        if not rows[y]:
            y += 1
            continue
        y1 = y
        while y1 < h and rows[y1]:
            y1 += 1
        cover = sum(rows[y:y1])
        mid = sum((k + 0.5) * rows[k] for k in range(y, y1)) / cover
        bands.append(((mid - cover / 2) / h, (mid + cover / 2) / h))
        y = y1
    if not bands:
        raise ConvError(f"defroster {mat.name}: no wires in its picture")
    return bands


def defrost_wires(tris, bands, src, drop_ends=False):
    """[Tri] of material src: the heater wires of a defroster's triangles (FM2023 UV0 repeating its picture), each band
    of each repeat cut out of the triangles it crosses (clip_uv) - FM4's `defrost_lines` is the wires as thin geometry
    (the Cayman R '12: 1 mm strips, the F430's 2 mm, a millimetre or so inside the rear glass).
    drop_ends (registry defrost_drop_end_wires): the first and last wire of the glass left out - FM2023's repeat ends in a
    stub at a pane's edge (one wire bent into the black border, a 13 cm piece at the other edge)."""
    out = []
    ends = None
    if drop_ends:
        hit = {k + b0 for t in tris for vs in [[q[1] for q in t.uv0]]
               for k in range(math.floor(min(vs)) - 1, math.ceil(max(vs)) + 1) for b0, b1 in bands
               if not (k + b1 <= min(vs) or k + b0 >= max(vs))}
        ends = {min(hit), max(hit)} if hit else set()
    for t in tris:
        vs = [q[1] for q in t.uv0]
        for k in range(math.floor(min(vs)) - 1, math.ceil(max(vs)) + 1):
            for b0, b1 in bands:
                if k + b1 <= min(vs) or k + b0 >= max(vs):
                    continue
                if ends and k + b0 in ends:
                    continue
                for g in clip_uv(t, ((1, k + b0, 1), (1, k + b1, -1)), src):
                    g.uv0 = None
                    out.append(g)
    return out


def bake_decals(pieces, atlas, tex, report):
    """FM2023's interior decals (decal_kind) into the sheet.  Each LOD0 cockpit triangle list of a decal
    material is split into UV islands; an island within 0..1 (DECAL_UV_LIMIT) takes the texels it covers (its
    UV0 bounding box, 2 texels round) from the decal's picture, overlapping crops of one picture merged, at the
    picture's own resolution in the SHEET sheet; its triangles get copies whose UV0 addresses the crop, in
    `badge` (labels) or `gauge_emissive` (dial faces).  Islands that repeat their texture stay flat."""
    plan = []                                   # (key, kind, style, [(island tris, texel rect)], rest)
    crops = defaultdict(list)                   # (style, reduction) -> island texel rects
    split_caps = {}                             # (style, reduction) -> merge cap of a badge cut in pieces (badge_max_side)
    for key, (levels, tris) in list(pieces.lists.items()):
        part, mat4, sw, mesh = key
        # A sticker's lower-detail meshes too: flat they drew black plates (the 2021 AMG ONE's hood star on the car's paint
        # at a distance and on every AI car, which never gets LOD0)
        if not tris or tris[0].uv0 is None or mat4 in MIRRORS or mat4 == "digital_gauge" or \
                (0 not in levels and not livery_sticker(tris[0].src) and not tris[0].src.outside):
            continue
        # a badge inside the car (the 2015 Cayman GTS's Porsche crest on the steering wheel) is a cockpit label: the
        # interior sheet, FM4's cut-out `badge` (outside, FM4's paint shader in the outside sheet); drawn flat it was
        # the crest's mean brown
        kind = decal_kind(tris[0].src) or (("label" if part in INTERIOR_DECAL_PARTS else "badge")
                                           if badge_decal(tris[0].src) else None)
        if tris[0].src.outside:
            kind = "badge"                      # an outside label (outside_label): the Emira's nose roundel
        if not kind:
            continue
        style = decal_style(tris[0].src, "label" if kind == "badge" else kind)
        size = decal_size(tex, style)
        if size is None:
            continue
        tw, th = size
        mapped, rest = [], []
        if tris[0].src.outside:
            tris = clip_to_picture(tris)
            if not tris:
                continue
        for isl in _islands(tris):
            us = [q[0] for i in isl for q in tris[i].uv0]
            vs = [q[1] for i in isl for q in tris[i].uv0]
            if min(us) < -DECAL_UV_LIMIT or max(us) > 1 + DECAL_UV_LIMIT or min(vs) < -DECAL_UV_LIMIT or \
                    max(vs) > 1 + DECAL_UV_LIMIT:
                rest += [tris[i] for i in isl]
                continue
            rect = (max(0, math.floor(max(0.0, min(us)) * tw) - 2), max(0, math.floor(max(0.0, min(vs)) * th) - 2),
                    min(tw, math.ceil(min(1.0, max(us)) * tw) + 2), min(th, math.ceil(min(1.0, max(vs)) * th) + 2))
            # texels per metre on the part: sqrt(UV area in texels / surface area)
            uv_area = sum(abs((t.uv0[1][0] - t.uv0[0][0]) * (t.uv0[2][1] - t.uv0[0][1]) -
                              (t.uv0[2][0] - t.uv0[0][0]) * (t.uv0[1][1] - t.uv0[0][1])) / 2
                          for t in (tris[i] for i in isl)) * tw * th
            area = sum(tris[i].area for i in isl)
            # the island's reduction: halved until under DECAL_MAX_DENSITY, at least 8 texels kept across;
            # islands are merged only with islands of the same reduction (a dense stalk symbol would
            # otherwise shrink the whole symbols sheet)
            dens = math.sqrt(uv_area / area) if area > 1e-9 else 0.0
            f = 1
            # a car's own badge_density for the close view only: meshes of LOD1-5 alone keep BADGE_DENSITY (the Emira's rear
            # LOTUS lettering, LOD2-4 only, at 4096 per metre wanted 520 x 76 texels the sheet did not have)
            limit = ((BADGE_MAX_DENSITY if 0 in levels else BADGE_DENSITY) if kind == "badge"
                     else DECAL_PART_DENSITY.get(part, DECAL_MAX_DENSITY))
            if BADGE_TEXTURE_DENSITY and kind == "badge" and 0 in levels:
                pic = tris[0].src.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1] if tris[0].src.eff else None
                if pic and str(pic).lower() in BADGE_TEXTURE_DENSITY:
                    limit = BADGE_TEXTURE_DENSITY[str(pic).lower()]
            while dens / f > limit and min(rect[2] - rect[0], rect[3] - rect[1]) / (2 * f) >= 8:
                f *= 2
            # and at most DECAL_MAX_SIDE texels a side (the 2023 Lotus Emira's door speaker grille, a 2048 perforation
            # picture: 943 x 482 under DECAL_MAX_DENSITY, the interior sheet's whole width)
            # (registry badge_max_side: a LOD0 outside badge's own cap, BADGE_MAX_SIDE)
            side = BADGE_MAX_SIDE if kind == "badge" and 0 in levels else DECAL_MAX_SIDE
            while max(rect[2] - rect[0], rect[3] - rect[1]) / f > side:
                f *= 2
            if side > DECAL_MAX_SIDE and (rect[2] - rect[0]) / f > DECAL_MAX_SIDE:
                # registry badge_max_side: a badge wider than DECAL_MAX_SIDE at its reduction is cut into pieces along
                # its picture's u, on columns of the picture common to every island of it (so the doors' and the tail's
                # pieces merge), each piece its own crop with 2 texels of its neighbours (no seam at the cut): one crop of
                # the whole found no room beside the livery layout
                n = -(-tw // (f * (DECAL_MAX_SIDE - 8)))
                col = -(-tw // n)
                split_caps[(style, f)] = col + 8
                for k, ptris in split_u([tris[i] for i in isl], [c * col / tw for c in range(n + 1)]):
                    pr = (max(rect[0], k * col - 2), rect[1], min(rect[2], (k + 1) * col + 2), rect[3])
                    mapped.append((ptris, pr, f))
                    crops[(style, f)].append(pr)
                continue
            mapped.append(([tris[i] for i in isl], rect, f))
            crops[(style, f)].append(rect)
        if mapped:
            plan.append((key, kind, style, mapped, rest))
    merged = {sf: _merge_rects(rects, cap=split_caps.get(sf)) for sf, rects in crops.items()}
    # a merged crop too wide for the sheet (a row of tiny tick islands across a dial sheet merged over 1,000 texels
    # wide: the 1024 interior sheet has no room for it) is merged again with each crop kept to DECAL_MAX_SIDE; a crop
    # that fits is merged as before
    for sf, rects in crops.items():
        if sf not in split_caps and any(max(r[2] - r[0], r[3] - r[1]) / sf[1] > DECAL_MERGE_FIT for r in merged[sf]):
            merged[sf] = _merge_rects(rects, cap=DECAL_MAX_SIDE * sf[1])
    counts = Counter()
    for (part, mat4, sw, mesh), kind, style, mapped, rest in plan:
        tw, th = decal_size(tex, style)
        copies = []
        # outside badges go in the outside sheet (nodamage / damage / lights), beside the livery layout
        sheet = "exterior" if kind == "badge" else "interior"
        # registry paint_stripes (PAINT_STRIPES): a factory colour's StripeColors tint replaces every opaque texel of the
        # outside sheet, a badge's picture on the paint shader too (a manual car's bonnet crest drew as a stripe-coloured
        # shape): the LOD0 badges then go on `badge`, cut out, their picture's transparent texels in its nearest opaque
        # colour (bleed_rgb: no dark rim at the cut's edge and lower mips)
        # (registry stripe_badges_cut, STRIPE_BADGES_CUT: the same for a stripe_schemes / stripe_paint car)
        cut = (PAINT_STRIPES is not None or STRIPE_BADGES_CUT) and kind == "badge" and not (livery_sticker(mapped[0][0][0].src)
                                                                     or mapped[0][0][0].src.outside)
        for isl, rect, f in mapped:
            m = next(r for r in merged[(style, f)] if r[0] <= rect[0] and r[1] <= rect[1] and r[2] >= rect[2]
                     and r[3] >= rect[3])
            x, y, w, h = atlas.place(("decal", style, m, f),
                                     (lambda s=style, r=m, f=f: bleed_rgb(*decal_pixels(tex, s, r, f))) if cut else
                                     (lambda s=style, r=m, f=f: decal_pixels(tex, s, r, f)), sheet=sheet)
            size = atlas.ext_size if atlas.sheet[("decal", style, m, f)] == "exterior" else atlas.size

            def to_sheet(u, v, x=x, y=y, w=w, h=h, m=m, f=f, size=size):
                px = min(w - 0.5, max(0.5, (u * tw - m[0]) / f))
                py = min(h - 0.5, max(0.5, (v * th - m[1]) / f))
                return (x + px) / size, (y + py) / size
            for t in isl:
                g = Tri(t.p, t.src, t.ao)
                g.n = t.n
                g.uv = tuple(to_sheet(*q) for q in t.uv0)
                copies.append(g)
        # outside badges on FM4's paint shader (`body`): it shows the sheet's art where its alpha is 1 and the
        # car's paint where 0, so the badge quad's cut-away corners take the car's colour; on `badge` they
        # drew the picture's black there at the edges and lower mips (a dark smudge round a nose badge); the
        # badge pictures sit in the outside sheet's free area, where the livery never draws A livery sticker
        # over carbon or a grille (Source.sticker_shading) has no paint to show there: `badge`, cut out
        mat_new = "gauge_emissive" if kind == "gauge" else ("body" if kind == "badge" and not
                                                            mapped[0][0][0].src.off_paint and not cut else "badge")
        levels = pieces.lists[(part, mat4, sw, mesh)][0]
        sticker = livery_sticker(mapped[0][0][0].src) or mapped[0][0][0].src.outside
        if levels - {0} and not sticker:
            # a mesh serving LOD1-5 too keeps its flat copy there (the decal is LOD0's)
            pieces.put(part, mat4, sw, (mesh, "lower"), sorted(levels - {0}), [t for isl, _, _ in mapped for t in isl])
        pieces.lists[(part, mat4, sw, mesh)][1] = rest
        pieces.put(part, mat_new, sw, (mesh, "decal"), sorted(levels) if sticker else [0], copies)
        counts[f"{mapped[0][0][0].src.name} ({mat_new})"] += len(copies)
        if rest:
            counts[f"{mapped[0][0][0].src.name} (left flat: repeating)"] += len(rest)
    used = sum(v[2] * v[3] for k, v in atlas.images.items() if k[0] == "decal")
    by_f = Counter()
    for (style, f), rects in merged.items():
        by_f[f] += len(rects)
    report["interior decals"] = (f"{sum(len(r) for r in merged.values())} pictures (reduced " +
                                 ", ".join(f"{f}x: {n}" for f, n in sorted(by_f.items())) +
                                 f"), {used:,} texels of the {atlas.size} sheet; triangles: " +
                                 ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))


# ----------------------------------------------------------------------------------------------
# Interior surface looks: FM4's own detail maps where it has them, FM2023's repeating
# pictures where it does not.
#
# FM4's cockpit materials read shared detail maps (Shared.zip textures.xml: bump_plastic plastic_NRM,
# bump_leather leather_NRM, bump_stitching stitches_BUMP; carbon_fiber carbonFiber / carbonFiberNormal)
# through a tiling coordinate: the R8's cockpit bump_leather / bump_plastic over UV1 (UV0 on its sheet
# colour), carbon_fiber over UV0 (inside and out) [V: the R8's UV ranges, -177..198 and -356..-38].  The
# densities are measured off the donor's own files (tiling_density).  FM2023's leather grain, plastic grain
# and carbon weave map onto these; its perforation (seat inserts) and stitching (seams) FM4 has no map for:
# they become pictures in the sheet, the triangles cut along the picture's repeats (split_by_grid).

PARAM_UV_SCALE = (0x19A7D8F1, 0x4A3D8375)   # a material's texture repeats per UV unit, U and V [I: 2-5 on the
                                            # NSX's leathers and alcantara, 1 on stitches and labels]
HOLE_DARK = (14, 12, 12)                    # a perforation's hole (the rotor's holes are painted dark too)
TILE_MAX_CELLS = 64                         # a triangle spanning more repeats than this stays as it was
TILE_PATTERN_CELLS = 1024                   # and a pattern's (tile_pattern: a grille disc's fan, 15 x 15 repeats)
TILE_STRIP = 512                            # texels of a stitch picture's strip of repeats
TILE_MAX_SIDE = 512                        # texels a side of one repeat's picture at most


def tile_kind(mat):
    """'stitch' (FM2023's stitch_ch1 seams: cut-out stitches), 'perforated' (perforated leather), or None."""
    b = mat.base.lower()
    base = (mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, ""))[1] or "").lower()
    if "\\detail\\stitch" in b:
        return "stitch"
    if "\\leather\\" in b and "perforated" in base:
        return "perforated"
    if mat.tile:
        # registry fabric_tiles: a woven pattern's repeat under the fabric's FM4 material, as perforated leather
        return "perforated"
    if TILE_PATTERNS and tile_pattern(mat):
        return "pattern"
    return None


def box_uv(t, density):
    """Per-corner (u, v) of a triangle's box projection: its corners on the plane across its normal's largest
    axis, times `density` (repeats per metre)."""
    if t.fn is None:
        return ((0.0, 0.0),) * 3
    f0, f1, f2 = abs(t.fn[0]), abs(t.fn[1]), abs(t.fn[2])
    # the largest axis, the first of equal ones (as max(range(3), key=...))
    u_ax, v_ax = ((0, 1) if f2 > f1 else (0, 2)) if f1 > f0 else ((0, 1) if f2 > f0 else (2, 1))
    a, b, c = t.p
    return ((a[u_ax] * density, a[v_ax] * density), (b[u_ax] * density, b[v_ax] * density),
            (c[u_ax] * density, c[v_ax] * density))


# Forged carbon (registry "forged_carbon": true).  FM2023's forged composite is carbonfiber.materialbin with
# froged_carbonfiber_normal / _rmao (1024, PARAM_UV_SCALE 5): one flat dark colour (0.0137 linear), the marbling only
# in the roughness (rmao red: gloss near 0, matte flakes near 235) and the normal map.  FM4 has no forged carbon: its
# carbon_fiber reads Shared.zip's woven carbonFiber only (textures.xml: %SHAREDCARFOLDER%).  Two FM4 materials read a
# picture of the car's own over a tiling UV0 [V: Shared.zip textures.xml, ShaderSettings\Normal.xml; FM4's cars]:
# outside `badge2` (Badge2Sampler: badge2.xds, %CARFOLDER%, !SuperLOD; a gloss shader, specular 4 at power 128, Fresnel
# 1.0; the SLS AMG's bumper mesh, UV0 18-36 repeats per metre), inside `wood` (CockpitWoodSampler: wood.xds, Cockpit
# only; FM4's own Sesto Elemento '11 draws its forged-composite dash with it, a 128 x 64 speckle).  FM2023's UV0 is no
# tiling coordinate on these parts (0.01 to 19 repeats per metre): the picture is box-projected at PARAM_UV_SCALE repeats
# per metre (flakes 0.6-1.6 cm, as FM2023's showroom shows them).  FM4's badge2 reflects evenly, FM2023's matte flakes do
# not: the picture carries them darker (FORGED_MATTE) than the gloss (FORGED_GLOSS), with the normal map's relief.
FORGED_SIZE = 512
FORGED_GLOSS, FORGED_MATTE = 36.0, 18.0     # sRGB of the gloss and the matte flakes
FORGED_RELIEF = 0.5                         # the normal map's shading, a fraction (KNOCKOFF_LIGHT)
PARAM_CARBON_NORMAL, PARAM_CARBON_RMAO = 0xEC13FF23, 0xBAA9FAA5   # carbonfiber.materialbin's maps [V: the forged ones]
FORGED_FILES = {"badge2": "badge2.xds", "wood": "wood.xds"}


def is_forged(mat):
    """FM2023 forged carbon: a carbon material on the forged maps."""
    v = mat.eff.get(PARAM_CARBON_RMAO, (None, None))
    return mat.family == "carbon" and v[0] == 6 and bool(v[1]) and "forged_carbon" in v[1].lower().replace("froged", "forged")


def forged_picture(tex, mat, size=FORGED_SIZE):
    """(size, size, RGBA bytes) of FM2023's forged carbon for badge2 / wood: FORGED_GLOSS to FORGED_MATTE by the
    roughness, shaded by the normal map's relief, each texel the mean of the source texels it covers."""
    rw, rh, rpx = tex.get(mat.eff[PARAM_CARBON_RMAO][1])
    nw, nh, npx = tex.get(mat.eff[PARAM_CARBON_NORMAL][1])
    ll = math.sqrt(sum(v * v for v in KNOCKOFF_LIGHT))
    lx, ly, lz = (v / ll for v in KNOCKOFF_LIGHT)
    out = bytearray(size * size * 4)
    for j in range(size):
        for i in range(size):
            acc, n = 0.0, 0
            for y in range(j * rh // size, max(j * rh // size + 1, (j + 1) * rh // size)):
                for x in range(i * rw // size, max(i * rw // size + 1, (i + 1) * rw // size)):
                    rough = rpx[(y * rw + x) * 4] / 255.0
                    o = ((y * nh // rh) * nw + x * nw // rw) * 4
                    nx, ny = npx[o] / 127.5 - 1.0, npx[o + 1] / 127.5 - 1.0
                    nz = math.sqrt(max(0.0, 1.0 - nx * nx - ny * ny))
                    shade = (nx * lx + ny * ly + nz * lz) / lz
                    acc += (FORGED_GLOSS + (FORGED_MATTE - FORGED_GLOSS) * rough) * (1.0 + FORGED_RELIEF * (shade - 1.0))
                    n += 1
            v = min(255, max(0, round(acc / n)))
            o = (j * size + i) * 4
            out[o:o + 4] = bytes((v, v, v, 255))
    return size, size, bytes(out)


def forged_parts(pieces, report):
    """{FM4 material: an FM2023 forged material} of the forged carbon moved off carbon_fiber (registry forged_carbon):
    cockpit parts onto `wood`, the rest onto `badge2`, UV0 box-projected at the material's repeats per metre."""
    used, counts = {}, Counter()
    for key in [k for k in pieces.lists if k[1] == "carbon_fiber"]:
        levels, tris = pieces.lists[key]
        if not tris or not is_forged(tris[0].src):
            continue
        part, _, sw, mesh = key
        mat = "wood" if part in INTERIOR_DECAL_PARTS else "badge2"
        rep = tris[0].src.eff.get(PARAM_UV_SCALE[0], (None, 5.0))[1] or 5.0
        for t in tris:
            t.uv = box_uv(t, rep)
        del pieces.lists[key]
        new = (part, mat, sw, mesh)
        if new in pieces.lists:
            pieces.lists[new][1] += tris
        else:
            pieces.lists[new] = [levels, tris]
        used.setdefault(mat, tris[0].src)
        counts[f"{part} {mat}"] += len(tris)
    if used:
        report["forged carbon"] = (f"{FORGED_SIZE}-texel pictures of FM2023's forged maps on "
                                   + ", ".join(f"{m} ({FORGED_FILES[m]})" for m in sorted(used)) + "; triangles: "
                                   + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    return used


# Matte woven carbon (registry "matte_carbon": {"materials": [FM2023 names], "repeats": per metre}).
# FM4 has one woven carbon, `carbon_fiber` (Shared.zip's carbonFiber, one per-car setting block):
# FM2023's W16 hypercar has gloss carbon (the spine, plastic_CH1_Custom) and matte (the sills and
# lower body, carbonfiber_005) on the same material and maps. The matte one goes to `badge2` (the
# car's own badge2.xds over a tiling UV0, as forged carbon) with a picture of FM2023's weave -
# carbonfiber_001's 2x2 twill mask (which tow runs where) in two dark tones, shaded by its fibre
# normal map - and the registry's shader_settings toning badge2 down from FM4's full gloss. FM2023's
# UV0 is no tiling coordinate here (0.18 units per metre): box-projected at "repeats". sRGB of the
# mask's two tow directions. 24 / 36 at 5 mm tows read as plain black; FM4's own carbon_fiber draws
# its weave between diffuse 0.05 and 0.10 linear (Normal.xml CarbonFiberDiffuseColor / 2), a 2 x step.
# 28 / 72 (0.011 / 0.065, 6 x) at FM2023's tow size read too strong: FM4's own 2 x, 0.021 / 0.040
WEAVE_TONES = (40.0, 56.0)
WEAVE_REPEATS = 25.0                        # the 1024 tile holds 4 tows a side: 1 cm tows


def woven_picture(tex, mat, size=FORGED_SIZE):
    """(size, size, RGBA bytes) of FM2023's woven carbon for badge2: WEAVE_TONES by the twill mask, shaded by the
    normal map's relief, each texel the mean of the source texels it covers."""
    mw, mh, mpx = tex.get(mat.eff[PARAM_CARBON_RMAO][1])
    nw, nh, npx = tex.get(mat.eff[PARAM_CARBON_NORMAL][1])
    ll = math.sqrt(sum(v * v for v in KNOCKOFF_LIGHT))
    lx, ly, lz = (v / ll for v in KNOCKOFF_LIGHT)
    a, b = WEAVE_TONES
    out = bytearray(size * size * 4)
    for j in range(size):
        for i in range(size):
            acc, n = 0.0, 0
            for y in range(j * mh // size, max(j * mh // size + 1, (j + 1) * mh // size)):
                for x in range(i * mw // size, max(i * mw // size + 1, (i + 1) * mw // size)):
                    t = mpx[(y * mw + x) * 4] / 255.0
                    o = ((y * nh // mh) * nw + x * nw // mw) * 4
                    nx, ny = npx[o] / 127.5 - 1.0, npx[o + 1] / 127.5 - 1.0
                    nz = math.sqrt(max(0.0, 1.0 - nx * nx - ny * ny))
                    shade = (nx * lx + ny * ly + nz * lz) / lz
                    acc += (a + (b - a) * t) * (1.0 + FORGED_RELIEF * (shade - 1.0))
                    n += 1
            v = min(255, max(0, round(acc / n)))
            o = (j * size + i) * 4
            out[o:o + 4] = bytes((v, v, v, 255))
    return size, size, bytes(out)


def matte_carbon_parts(pieces, names, repeats, report):
    """An FM2023 woven material of the outside's matte carbon moved off carbon_fiber onto badge2 (registry matte_carbon),
    UV0 box-projected at `repeats` per metre; None if there was none.  The cabin's (INTERIOR_DECAL_PARTS) stays."""
    used, counts = None, Counter()
    for key in [k for k in pieces.lists if k[1] == "carbon_fiber"]:
        levels, tris = pieces.lists[key]
        part, _, sw, mesh = key
        if not tris or tris[0].src.name.lower() not in names or part in INTERIOR_DECAL_PARTS:
            continue
        for t in tris:
            t.uv = box_uv(t, repeats)
        del pieces.lists[key]
        new = (part, "badge2", sw, mesh)
        if new in pieces.lists:
            pieces.lists[new][1] += tris
        else:
            pieces.lists[new] = [levels, tris]
        used = used or tris[0].src
        counts[part] += len(tris)
    if used is not None:
        report["matte carbon"] = (f"{', '.join(sorted(names))} on badge2 (badge2.xds: {FORGED_SIZE}-texel picture of "
                                  f"FM2023's weave, {repeats:g} repeats per metre); triangles: "
                                  + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    return used


# Relief metals (registry "relief_metals": {"materials": ["file:material", ...], "tone", "relief", "why"}). An
# FM2023 metal whose only pattern is its normal map: the V12 hybrid's exhaust heat shields (engineBay_a's
# metal_CH1_Custom: titanium.materialbin, its flat sandblasted titanium colour (178, 170, 162) under the
# leaf_waste normal map, a crumpled foil, 2 repeats a UV unit over a UV0 of 2 units a metre: 25 cm a repeat,
# the map's strength 0xCD6B029B 1.753 [I: the name]). fm4_material draws such a metal as one flat matte_colors
# texel. FM4 has no normal map on its outside materials but badge2 (the car's own badge2.xds tiled over UV0, a
# gloss shader; forged carbon's): the triangles go there over FM2023's own UV0 x its repeats, and the picture
# is the colour shaded by the normal map's relief (relief_metal_picture). One badge2 picture a car: not with
# forged or matte carbon. Unset, such metals stay flat, as on the cars converted before it.
PARAM_NORMAL_STRENGTH = 0xCD6B029B          # [I: 1.753 on the crumpled foil, 0.822 on a mirror-finish metal; absent = 1]
RELIEF_METAL_LIGHT = (-0.45, 0.55, 0.70)    # KNOCKOFF_LIGHT's: from above, a little from the left, toward the viewer
RELIEF_METAL_POWER = 4                      # the reflection's lobe: a metal shows its relief by what it reflects.  A
                                            # lambert term on the foil read as paper (scratch variants A-D)


def relief_metal_picture(tex, mat, tone=1.0, relief=1.0, size=FORGED_SIZE):
    """(size, size, RGBA bytes) of an FM2023 metal for badge2: its colour (Mat.colour, sRGB) x tone, shaded by its normal
    map (two-channel, z rebuilt; x / y times the map's strength) as 1 - relief + relief x e, e the light reflected toward
    the viewer (the view straight on, (r . light) ^ RELIEF_METAL_POWER) over the flat surface's, in linear light, each
    texel the mean of the source texels it covers."""
    import numpy as np
    w, h, px = tex.get(mat.eff[PARAM_NORMAL_TEXTURE][1])
    a = np.frombuffer(bytes(px), np.uint8).reshape(h, w, 4).astype(np.float64)
    nx, ny = a[..., 0] / 127.5 - 1.0, a[..., 1] / 127.5 - 1.0
    nz = np.sqrt(np.clip(1.0 - nx * nx - ny * ny, 0.0, 1.0))
    s = mat.eff.get(PARAM_NORMAL_STRENGTH, (None, 1.0))
    s = float(s[1]) if s[0] == 2 else 1.0
    nx, ny = nx * s, ny * s
    ln = np.sqrt(nx * nx + ny * ny + nz * nz) + 1e-12
    nx, ny, nz = nx / ln, ny / ln, nz / ln
    lv = np.array(RELIEF_METAL_LIGHT, np.float64) / math.sqrt(sum(v * v for v in RELIEF_METAL_LIGHT))
    # the view (0, 0, 1) reflected about the normal
    rx, ry, rz = 2 * nz * nx, 2 * nz * ny, 2 * nz * nz - 1
    e = (np.clip(rx * lv[0] + ry * lv[1] + rz * lv[2], 0.0, None) / lv[2]) ** RELIEF_METAL_POWER
    shade = 1.0 - relief + relief * e
    col = np.array([_lin(float(c)) for c in (mat.colour or (128, 128, 128))], np.float64) * tone
    lin = shade[..., None] * col
    f = max(1, w // size)
    lin = lin[:size * f, :size * f].reshape(size, f, size, f, 3).mean(axis=(1, 3))
    srgb = np.where(lin <= 0.0031308, lin * 12.92, 1.055 * np.power(np.clip(lin, 0.0, 1.0), 1 / 2.4) - 0.055)
    out = np.empty((size, size, 4), np.uint8)
    out[..., :3] = np.clip(np.round(srgb * 255), 0, 255)
    out[..., 3] = 255
    return size, size, out.tobytes()


def relief_metal_parts(pieces, report):
    """The relief metals (Mat.relief, registry relief_metals) moved onto badge2, UV0 = FM2023's UV0 x its repeats per UV
    unit (PARAM_UV_SCALE); the first such material (its picture), or None."""
    used, counts = None, Counter()
    for key in list(pieces.lists):
        levels, tris = pieces.lists[key]
        if not tris or not getattr(tris[0].src, "relief", False):
            continue
        part, mat4, sw, mesh = key
        src = tris[0].src
        su, sv = (src.eff[h][1] if src.eff.get(h, (None,))[0] == 2 else 1.0 for h in PARAM_UV_SCALE)
        for t in tris:
            if t.uv0 is None:
                raise ConvError(f"registry relief_metals: {src.name} on {part} has no UV0")
            t.uv = tuple((c[0] * su, c[1] * sv) for c in t.uv0)
        del pieces.lists[key]
        new = (part, "badge2", sw, mesh)
        if new in pieces.lists:
            pieces.lists[new][1] += tris
        else:
            pieces.lists[new] = [levels, tris]
        if used is not None and (used.eff.get(PARAM_NORMAL_TEXTURE), used.colour) != (src.eff.get(PARAM_NORMAL_TEXTURE),
                                                                                   src.colour):
            raise ConvError(f"registry relief_metals: {used.name} and {src.name} want different badge2 pictures")
        used = used or src
        counts[f"{part} {mat4} -> badge2"] += len(tris)
    if used is not None:
        report["relief metals"] = (f"{used.name} on badge2 (badge2.xds: {FORGED_SIZE}-texel picture of "
                                   f"{used.eff[PARAM_NORMAL_TEXTURE][1].rsplit(chr(92), 1)[-1]} over {used.colour}); "
                                   "triangles: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    return used


# Showroom-level patches (registry "slod_patches": {FM2023 file base: {"materials": [...], "margin": m}}).
# FM2023's LOD0 of the V6 hybrid's rear bumper cuts its graded perforations as squares; its showroom level
# (the file's __SLOD twin, 72,374 paint triangles to LOD0's 10,787, too many for FM4's 16-bit index) cuts
# them as hexagons (panel.png, panel_slod.png). The holes are the SLOD paint's small boundary loops
# (SLOD_HOLE: 2 mm - 4 cm across); round each, within its radius plus the margin, the SLOD's triangles of
# the named materials replace LOD0's (a SLOD triangle with any corner there is taken, a LOD0 one with
# every corner there is left out, so the two overlap at the region's edge rather than leave a gap).
SLOD_MARGIN = 0.010
SLOD_HOLE = (0.002, 0.04)


def slod_patch_region(zip_path, base, patch, report):
    """(the file's SLOD model, near(point) -> True within a hole's reach), FM2023 space."""
    found = [d for rel, d in modelbin.entries(str(zip_path), (f"*/{base}__slod.modelbin",))]
    if not found:
        raise ConvError(f"registry slod_patches: no {base}__SLOD.modelbin")
    smd = modelbin.Model(found[0])
    hole_mat = patch.get("hole_material", patch["materials"][0]).lower()
    edges = Counter()
    for m in smd.meshes:
        if (smd.materials.get(m["material"]) or "").lower() != hole_mat or "S" not in m["levels"]:
            continue
        for tri in smd.triangles(m):
            k = [tuple(round(c, 5) for c in v[:3]) for v in tri]
            for a, b in ((k[0], k[1]), (k[1], k[2]), (k[2], k[0])):
                edges[(a, b) if a < b else (b, a)] += 1
    nbr = defaultdict(list)
    for (a, b), n in edges.items():
        if n == 1:
            nbr[a].append(b)
            nbr[b].append(a)
    holes, seen = [], set()
    for start in list(nbr):
        if start in seen:
            continue
        loop, stack = [], [start]
        seen.add(start)
        while stack:
            v = stack.pop()
            loop.append(v)
            for w in nbr[v]:
                if w not in seen:
                    seen.add(w)
                    stack.append(w)
        c = tuple(sum(v[k] for v in loop) / len(loop) for k in range(3))
        r = max(math.dist(v, c) for v in loop)
        if SLOD_HOLE[0] / 2 <= r <= SLOD_HOLE[1] / 2:
            holes.append((c, r))
    if not holes:
        raise ConvError(f"registry slod_patches: {base}__SLOD's {hole_mat} has no holes")
    margin, cell = patch.get("margin", SLOD_MARGIN), 0.02
    grid = defaultdict(list)
    for c, r in holes:
        grid[tuple(math.floor(c[k] / cell) for k in range(3))].append((c, r))
    reach = max(r for _, r in holes) + margin
    span = math.ceil(reach / cell)

    def near(p):
        g = [math.floor(p[k] / cell) for k in range(3)]
        for dx in range(-span, span + 1):
            for dy in range(-span, span + 1):
                for dz in range(-span, span + 1):
                    for c, r in grid.get((g[0] + dx, g[1] + dy, g[2] + dz), ()):
                        if math.dist(p, c) <= r + margin:
                            return True
        return False
    report[f"showroom holes {base}"] = (f"{len(holes)} holes in {base}__SLOD's {hole_mat} (radius "
                                        f"{min(r for _, r in holes) * 1000:.1f}-{max(r for _, r in holes) * 1000:.1f} mm), "
                                        f"margin {margin * 1000:.0f} mm")
    return smd, near


# FM4's woven carbons: carbon_fiber and its twins carbon_fiber2 / 3, each its own block in ShaderSettings\Normal.xml (the
# same settings and samplers: Shared.zip's carbonFiber over UV0) and its own technique in the race shader packs
# (shaders_v16 / 16car / ui .fxobj name all three) [V: Shared.zip, media\shaders\Cars].  FM4's own disc cars draw the twins
# only in their showroom (SuperLOD) files.  A port puts a second finish of the same weave there by registry
# material_overrides (the V12 hybrid's matte side pods beside its gloss carbon): a per-car shader block of its own
CARBON_WEAVES = ("carbon_fiber", "carbon_fiber2", "carbon_fiber3")

# Source first (SOURCE_FIRST: offer SOURCE_FIRST_FROM_OFFER on, or registry "source_first"). Carbon: the
# weave's size from FM2023's own tiling (PARAM_UV_SCALE on its mask, two tows a tile, the same as FM4's
# carbonFiber), gloss or matte from each instance's CARBON_ROUGHNESS, and the car's <carbon_fiber> /
# <carbon_fiber2> blocks written whole (the donor's block left out; registry shader_settings still wins
# setting by setting). FM2023's own carbon colours (car_carbonfiber.shaderbin: 0.0097 / 0.0037 linear)
# read as carbon only under its clear coat and lighting; in FM4 they draw near black. The tones are
# matched to FM2023's look instead (carbon about 0.85 x the paint beside it): FM4's only own carbon tones
# (LAM_SestoElemento_11: 0.19, sheen 0.45 at power 5, Fresnel 1.1 / 0.135) with FM2023's stronger weave
# contrast (0.40), the pick on the hypercar, then in game "carbon needs to be darker": both tones x 2/3
# (0.13 / 0.27, the contrast kept), then: the clear coat as FM4's paint's index (1.55) at 0.6 of its
# reflection (the Sesto's 1.1 / 0.135, FM4's carbon default 1.95 / 0.15) and FM4's default sheen power 12
# (tighter than the Sesto's 5). Matte: the same tones without the clear coat's Fresnel and with a dull
# sheen (the matte block). Earlier cars are kept: before the offer, unset = as before. Also source
# first: FM2023's own vertex normals (source_mesh_normals; registry source_normals), the hood camera at
# FM4's own placement over the built windscreen (windscreen_base; registry hood_camera wins), the driver's
# hip from the skeleton's anchor_butt (driver_controls; registry hip_from_source) with FM4's most common
# BodyScale 1 / BodyLean 0 (registry driver_pose wins), the donor's StripeColors rows left out (registry
# donor_stripes) and the template colour row's body texture the car's own nodamage.tga (factory_colours)
SOURCE_FIRST = False
SOURCE_FIRST_FROM_OFFER = 3142
CARBON_ROUGHNESS = 0x18A539DD        # an FM2023 carbon instance's clear-coat roughness (car_carbonfiber.shaderbin default 0)
CARBON_MATTE_FROM = 0.2              # [I: the V12 hybrid's matte side pods 0.3 and interior 0.2; the hypercar's fenders 0.24-0.5]
CARBON_GLOSS_BLOCK = {"FresnelIndex": 1.55, "FresnelScalar": 0.6,
                      "CarbonFiberDiffuseColor": [0.13, 0.13, 0.13, 2.000151],
                      "CarbonFiberDiffuseColor2": [0.27, 0.27, 0.27, 0.0],
                      "CarbonFiberSpecularColor2": [0.45, 0.45, 0.45, 0.0], "CarbonFiberSpecularPower2": 12.0}
CARBON_MATTE_BLOCK = {"FresnelScalar": 0.0,
                      "CarbonFiberDiffuseColor": [0.13, 0.13, 0.13, 2.000151],
                      "CarbonFiberDiffuseColor2": [0.27, 0.27, 0.27, 0.0],
                      "CarbonFiberSpecularColor2": [0.25, 0.25, 0.25, 0.0], "CarbonFiberSpecularPower2": 3.0,
                      "CarbonFiberMipBias": 1.0}
SOURCE_SHADER_BLOCKS = {}            # FM4 material -> {setting: value}: the source-first blocks of this build (build_models)
SOURCE_SHADER_JOIN = {}              # FM4 material -> {setting: value}: source-first settings joined to the donor's block
# Source first, lamps: FM2023 keeps each lamp's brightness in LAMP_INTENSITY (powers of root 2: hypercar's tail
# strips and reversing lamp 128, its third brake lamp 90.5, head lamps 22.6, daytime lamps 5.66). FM4 lights a brake
# lamp with BrakeColor x its swatch's linear red and a reversing lamp with ReverseLightColor x its swatch. The glow
# per FM2023 unit the player settled on in game: the W16 hypercar's tails (3.6 x 0.644 / 64) and the third brake lamp
# (5 x 0.644 / 90.5) 0.036, the V12 hybrid's 5 x 0.644 / 64 0.050, the reversing lamp ("a little low" at 4, asked up:
# 6 x 0.855 / 128) 0.040 [I: the 918's dark 120 lens, 3 x 0.188 / 45 = 0.013, the odd one out]. The car's main lamp
# of each kind (the FM2023 material with the most LOD0 triangles on tail_light / reverse_light) sets the strength;
# FM4 has one per material, so a dimmer lamp on the same material glows as the main one unless its swatch is darker
LAMP_INTENSITY = 0xE76C20ED
LAMP_GLOW = 0.04
# Source first, grain and grille sizes (the list, item 3).  FM2023 tiles its leather, plastic and grille maps over UV set
# 1 x PARAM_UV_SCALE: set 1 is 2 units a metre on every mesh (the hypercar, LOD0: p10-p90 1.7-2.2 inside, 1.9-2.1
# outside), where UV0 is no tiling coordinate outside (0.01-0.16 units a metre) [V]; that set 1 carries the pattern is
# verified on the grilles (the hexagons' size) and inferred for leather and plastic [I: the shader
# code is not in the .shaderbin].  An unset PARAM_UV_SCALE is the shader's default, 3 in car_standard.shaderbin and
# car_standard_fabric.shaderbin (their default tables) [V].  A grain's size is its relief's main frequency (grain_cycles,
# cycles a tile): FM4's Shared.zip leather_NRM 17.5, plastic_NRM 9.8 (64 x 64); FM2023's lambskin 147.7, leather_fine
# 55.2, bull_leather_small_grain 235.2, bull_leather_large_grain 72.8 (its cells: about 40 a tile), plastic_fine_sand_grain
# 427.1 (1024) [V: measured; I: that it is the size the eye compares; the slopes' median frequency put FM4's pebbles at
# twice FM2023's sand grain, against the pictures].  FM4's bump_* materials read their map over a box
# projection (project_details), so the density is FM2023's tiles a metre x its frequency / FM4's.  A grille keeps
# FM2023's own set-1 mapping (as the honeycomb does) scaled by the root of the two patterns' openings a tile
# (grille_openings): FM4's grille1_alpha 8 diamonds, FM2023's ptn_grilldiamond_007 2 [V], both a centred square lattice
FM2023_UV1_PER_M = 2.0
SHADER_UV_SCALE = 3.0
FM4_GRAIN_CYCLES = {"bump_leather": 17.5, "bump_plastic": 9.8}
GRAIN_BINS = 8                       # grain_cycles' bins an octave
GRAIN_MAIN = 0.5                     # and its main lobe: the bins from this fraction of the largest
FM4_GRILLE_OPENINGS = {"grille1_alpha": 8}
GRILLE_OPENINGS_RANGE = (1, 64)      # a pattern whose count falls outside (strips, noise, solid) keeps the donor's box
# Source first, plastic finish (item 6). FM2023's roughness of a plastic is its rmao map's red
# (mean: smooth_rmao 0, plastic_fine_sand_grain 0.51, fine 0.47, metal_painted 0.25, corrugated
# 0.18) plus the instance's PLASTIC_ROUGH_OFFSET (plastic.materialbin 0.1, the instances -0.5
# to +0.42) [I: additive, by the values]. Against the player's calls on FM2023's dark plastics:
# matte at 0.205 (the 911 GT3 RS's engine-lid panel), 0.35 (its sills, vents, bumper lowers),
# 0.61 (the hypercar's rear honeycomb), 0.24-0.61; gloss kept at 0.104 / 0.187 / 0 (the
# Corvette's door blades, rear bumper, body trim). From PLASTIC_MATTE_FROM a dark plastic is
# FM4's matte_colors in its FM2023 colour; under it FM4's gloss black_glass as before
PLASTIC_ROUGH_OFFSET = 0x4E282123
PLASTIC_MATTE_FROM = 0.2
SOURCE_LIB = None                    # the FM2023 MaterialLib of a source-first build (build): its textures for the above
_SOURCE_MEASURES = {}


def _source_texture(game_path):
    """(w, h, RGBA bytes) of a library texture of SOURCE_LIB, or None."""
    lib = SOURCE_LIB
    if lib is None or not game_path:
        return None
    info = lib.tinfo.get(game_path.lower().split("textures\\", 1)[-1].replace("\\", "/"))
    if info is None:
        return None
    try:
        w, h, rgba = modelbin.swatch_rgba(lib.tz.read(info), 0)
    except ValueError:
        return None
    return w, h, bytes(rgba)


def grain_cycles(w, h, rgba):
    """A normal map's relief size (cycles a tile): the peak of its height field's energy per octave.  The height is the
    slopes (red / green about their means) integrated in Fourier space; its power summed over integer rings x the ring's
    frequency (energy per log band), averaged in GRAIN_BINS bins an octave, the largest bin refined on a parabola through
    its neighbours (log energy).  None for a flat map or a non-square one."""
    import numpy as np
    if w != h:
        return None
    a = np.frombuffer(rgba, np.uint8).reshape(h, w, 4)[..., :2].astype(np.float64)
    a -= a.mean((0, 1))
    f = np.fft.fftfreq(w) * w
    kx, ky = f[None, :], f[:, None]
    k2 = kx ** 2 + ky ** 2
    k2[0, 0] = 1.0
    hp = np.abs(kx * np.fft.fft2(a[..., 0]) + ky * np.fft.fft2(a[..., 1])) ** 2 / k2 ** 2
    hp[0, 0] = 0.0
    ring = np.bincount(np.rint(np.sqrt(k2)).astype(np.int64).ravel(), hp.ravel())[:w // 2 + 1]
    if ring.sum() <= 1e-9:
        return None
    k = np.arange(1, len(ring))
    b = np.floor(np.log2(k) * GRAIN_BINS).astype(np.int64)
    n = np.bincount(b)
    e = np.bincount(b, ring[1:] * k) / np.maximum(1, n)
    main = (n > 0) & (e >= GRAIN_MAIN * e.max())
    c = (np.arange(len(e)) + 0.5) / GRAIN_BINS
    return round(float(2 ** ((e[main] * c[main]).sum() / e[main].sum())), 1)


def grille_openings(w, h, rgba):
    """Openings a tile of a grille mask (texels under half: its alpha, or red when the alpha is flat): the Euler number
    of the open texels as closed squares on the torus (V - E + F), one a hole that is a disc."""
    import numpy as np
    a = np.frombuffer(rgba, np.uint8).reshape(h, w, 4)
    ch = a[..., 3] if a[..., 3].min() != a[..., 3].max() else a[..., 0]
    x = ch < 128
    rx, ry = np.roll(x, 1, 1), np.roll(x, 1, 0)
    return int((x | rx | ry | np.roll(rx, 1, 0)).sum() - (x | rx).sum() - (x | ry).sum() + x.sum())


def _source_measure(kind, game_path):
    key = (kind, game_path)
    if key not in _SOURCE_MEASURES:
        got = _source_texture(game_path)
        _SOURCE_MEASURES[key] = None if got is None else (grain_cycles if kind == "grain" else grille_openings)(*got)
    return _SOURCE_MEASURES[key]


def source_grain_density(mat, fm4_mat):
    """SOURCE_FIRST: box-projected repeats a metre of FM4's `fm4_mat` (bump_leather / bump_plastic) for FM2023's grain
    of `mat` (its normal map at PARAM_UV_SCALE over set 1), or None (no library normal map, a flat one)."""
    if not SOURCE_FIRST or fm4_mat not in FM4_GRAIN_CYCLES:
        return None
    f = _source_measure("grain", mat.eff.get(PARAM_NORMAL_TEXTURE, (None, None))[1])
    if not f:
        return None
    s = [mat.eff.get(h, (2, SHADER_UV_SCALE))[1] for h in PARAM_UV_SCALE]
    s = [v if isinstance(v, float) and v > 0 else SHADER_UV_SCALE for v in s]
    return FM2023_UV1_PER_M * math.sqrt(s[0] * s[1]) * f / FM4_GRAIN_CYCLES[fm4_mat]


def source_grille_scale(mat, fm4_mat):
    """SOURCE_FIRST: the factor on FM2023's grille UVs (set 1 x PARAM_UV_SCALE) for FM4's `fm4_mat`, or None (no
    pattern count in GRILLE_OPENINGS_RANGE)."""
    if not SOURCE_FIRST or fm4_mat not in FM4_GRILLE_OPENINGS:
        return None
    a = mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1]
    n = _source_measure("grille", a) if a and "flat_texture" not in a.lower() else None
    if n is None or not GRILLE_OPENINGS_RANGE[0] <= n <= GRILLE_OPENINGS_RANGE[1]:
        return None
    return math.sqrt(n / FM4_GRILLE_OPENINGS[fm4_mat])


def source_roughness(mat):
    """SOURCE_FIRST: an FM2023 instance's roughness (its rmao map's mean red + PLASTIC_ROUGH_OFFSET, 0..1), or None."""
    lib = SOURCE_LIB
    rm = mat.eff.get(PARAM_RMAO_TEXTURE, (None, None))[1]
    if not SOURCE_FIRST or lib is None or not rm:
        return None
    mean = lib.mean(rm)
    if mean is None:
        return None
    off = mat.eff.get(PLASTIC_ROUGH_OFFSET, (2, 0.0))[1]
    return min(1.0, max(0.0, mean[0] / 255 + (off if isinstance(off, float) else 0.0)))
LAMP_SETTINGS = (("BrakeColor", ("tail_light", "tail_light_lod0")),
                 ("ReverseLightColor", ("reverse_light", "reverse_light_lod0")))


def source_lamps(pieces, report):
    """SOURCE_FIRST: BrakeColor / ReverseLightColor from FM2023's lamp brightness (LAMP_INTENSITY, LAMP_GLOW) into
    SOURCE_SHADER_JOIN; the report's "lamps (source)" line."""
    notes = []
    for setting, mats in LAMP_SETTINGS:
        count = Counter()
        info = {}
        for (part, mat, sw, mesh), (levels, tris) in pieces.lists.items():
            if mat not in mats or 0 not in levels or not tris:
                continue
            src = tris[0].src
            v = src.eff.get(LAMP_INTENSITY, (None, None))[1]
            if not isinstance(v, float) or v <= 0:
                continue
            key = (src.name, v, sw[0] if setting == "BrakeColor" else max(sw[:3]))
            count[key] += len(tris)
        if not count:
            continue
        (name, inten, chan), n = max(count.items(), key=lambda kv: (kv[1], kv[0][1]))
        lin = _lin(float(chan))
        if lin <= 0:
            continue
        val = round(LAMP_GLOW * inten / lin, 3)
        rgba = [val, 0.0, 0.0, 0.0] if setting == "BrakeColor" else [val, val, val, 1.0]
        for m in mats:
            SOURCE_SHADER_JOIN.setdefault(m, {})[setting] = rgba
        notes.append(f"{setting} {val} ({name}, FM2023 brightness {inten:g}, {n} LOD0 triangles, swatch {chan})")
    if notes:
        report["lamps (source)"] = ("FM2023's lamp brightness x " + f"{LAMP_GLOW}" + " over the swatch's linear colour: "
                                    + "; ".join(notes))


def carbon_matte(mat):
    """SOURCE_FIRST: an FM2023 carbon instance whose clear-coat roughness makes it matte (CARBON_MATTE_FROM)."""
    v = mat.eff.get(CARBON_ROUGHNESS, (2, 0.0))[1]
    return SOURCE_FIRST and isinstance(v, float) and v >= CARBON_MATTE_FROM


def source_weave(tris):
    """(FM4 carbonFiber tiles a metre for FM2023's own weave, metres2) over carbon triangles.  FM2023's weave tile
    (carbonfiber_001's mask) is a 2 x 2 checker, two tows a tile, as FM4's carbonFiber is [V: the mask's 1024 texels flip
    twice a row and a column; the normal map's fibres turn square by square].  It repeats PARAM_UV_SCALE times
    a UV unit (default 50, car_carbonfiber.shaderbin) over UV set 1, FM2023_UV1_PER_M units a metre as its grain maps [I:
    UV0 is no tiling coordinate, 0.004-0.13 units a metre on the hypercar's panels]: 2 x scale tiles a metre in both
    games (50: a 5 mm tow).  The factor 2 was first read as four tows a tile box-projected at scale a metre: the same number.
    Area-weighted (Tri.area) over the triangles; forged carbon (its own maps and scale) is no weave and left out.  The
    sums in C when the library is there (newer_native.weave_sums), _weave_sums_py the reference."""
    scales = {}
    areas, per = [], []
    for t in tris:
        if is_forged(t.src):
            continue
        key = id(t.src)
        if key not in scales:
            v = t.src.eff.get(PARAM_UV_SCALE[0], (2, 50.0))[1]
            scales[key] = v if isinstance(v, float) and v > 0 else 50.0
        areas.append(t.area)
        per.append(scales[key])
    nat = _newer_native()
    got = nat.weave_sums(areas, per) if nat else None
    if got is None or nat.CHECK:
        ref = _weave_sums_py(areas, per)
        if got is not None:
            nat.check("weave_sums", got, ref)
        got = ref
    a3, s = got
    return (s / a3 if a3 else 0.0), a3


def _weave_sums_py(areas, scales):
    """source_weave's sums in Python (the reference): (the areas' sum, sum of area x 2 x scale) over areas >= 1e-8."""
    a3 = s = 0.0
    for area, v in zip(areas, scales):
        if area < 1e-8:
            continue
        a3 += area
        s += area * 2 * v
    return a3, s


def source_mesh_normals(md, m):
    """SOURCE_FIRST: FM2023's own vertex normals of one mesh (modelbin's triangle_normals: authored, hard edges already
    split vertices) in place of smooth_normals_subset's, as (9 floats a triangle: its
    corners in the order Source.load writes them, 0 / 2 / 1, FM4's axes, z negated, unit length; the triangles turned) or
    None (no NORMAL element, a corner out of the buffers, a stored length far off 1).  A triangle whose corners' normals
    point against the face the converter writes (their dots with its face normal summed below 0) has all three negated:
    a mesh with inverted winding has its normals inverted too (the 458's seatBeltR_a), and FM4 lights a face from its
    front.  The loop in C when the library is there (newer_native.mesh_normals), _mesh_normals_py the reference."""
    noff = md.normal_offsets.get(m["layout"])
    ib, pb, ab = md.index, md.buffers.get(-1), md.buffers.get(m["attr_buffer"])
    if noff is None or ib is None or pb is None or ab is None:
        return None
    nat = _newer_native()
    got = None
    if nat:
        w = md.bones[m["bone"]]["world"] if 0 <= m["bone"] < len(md.bones) else None
        got = nat.mesh_normals(ib.data, ib.stride, m["start"], m["count"], pb.data, pb.count, ab.data, ab.stride, ab.count,
                               m["base"], noff, m["scale"], m["offset"], w)
    if got is None or nat.CHECK:
        ref = _mesh_normals_py(md, m)
        if got is not None:
            nat.check("mesh_normals", (got[0].tolist(), got[1]), ref)
        return ref
    return got


def _mesh_normals_py(md, m):
    """source_mesh_normals in Python (the reference): (list of 9 floats a triangle, triangles turned) or None."""
    nt = md.triangle_normals(m)
    if nt is None:
        return None
    out, flipped = [], 0
    try:
        for ns, p in zip(nt, md.triangles(m)):
            if ns is None:
                return None
            a = (p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2])
            b = (p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2])
            c = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
            d = 0.0
            tri = []
            for n in ns:
                l2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2]
                if not (l2 >= 0.25 and l2 <= 2.25):
                    return None
                d = d + (c[0] * n[0] + c[1] * n[1] + c[2] * n[2])
                ln = math.sqrt(l2)
                tri.append((n[0] / ln, n[1] / ln, -(n[2] / ln)))
            if d < 0.0:
                tri = [(-x, -y, -z) for x, y, z in tri]
                flipped += 1
            out += [*tri[0], *tri[2], *tri[1]]
    except struct.error:
        return None
    return out, flipped


def _metal_badge_py(px, tw, th, rpx, rw, rh, lut, rgb):
    """Source.metal_badges' picture in Python (the reference): px (tw x th RGBA) with each texel's colour rgb where the
    rmao (rw x rh) is green, the tint table's (lut: 3 x 256, channel-major) elsewhere, mixed by that green; alpha kept."""
    buf = bytearray(px)
    for y in range(th):
        for x in range(tw):
            o = (y * tw + x) * 4
            g = rpx[((y * rh // th) * rw + x * rw // tw) * 4 + 1] / 255.0
            for k in range(3):
                buf[o + k] = round(rgb[k] * g + lut[k * 256 + px[o + k]] * (1 - g))
    return buf


def project_details(pieces, tmpl, report):
    """FM4's detail-map coordinates at the donor's densities: UV1 of the cockpit's bump_leather /
    bump_plastic, UV0 of carbon_fiber (box projections)."""
    dens = {m: tiling_density(tmpl["cockpit"], m, uvset=1, which="cockpit") for m in ("bump_leather", "bump_plastic")}
    carbon = {True: tiling_density(tmpl["cockpit"], "carbon_fiber", which="cockpit"),
              False: tiling_density(tmpl["lod0"], "carbon_fiber", which="lod0")}
    source_note = ""
    if SOURCE_FIRST:
        # the weave at FM2023's own size: CarbonFiberScale = FM2023's tiles a metre outside / the donor's outside UV0
        # density, and the inside's UV0 at FM2023's inside tiles / that scale (one scale for both: today the inside tow
        # came out at the donor's finer inside density).  Measured on LOD0 (a box_uv keeps a weave's size, any LOD)
        own = {k: [t for (part, mat, sw, mesh), (levels, tris) in pieces.lists.items()
                   if mat in CARBON_WEAVES and 0 in levels and is_cockpit_part(part) == k for t in tris] for k in (True, False)}
        src_out, m_out = source_weave(own[False])
        src_in, m_in = source_weave(own[True])
        scale = None
        if src_out and m_out:
            scale = src_out / carbon[False]
            if src_in and m_in:
                carbon[True] = src_in / scale
        elif src_in and m_in:
            scale = src_in / carbon[True]
        if scale:
            used = {mat for (part, mat, sw, mesh) in pieces.lists}
            for m, block in (("carbon_fiber", CARBON_GLOSS_BLOCK), ("carbon_fiber2", CARBON_MATTE_BLOCK)):
                if m in used:
                    SOURCE_SHADER_BLOCKS[m] = dict({"CarbonFiberScale": round(scale, 3)}, **block)
            source_note = (f"; source first: FM2023's weave as {src_out:.1f} FM4 tiles a metre outside "
                           f"({1000 / (2 * src_out) if src_out else 0:.2f} mm tow), {src_in:.1f} inside "
                           f"({1000 / (2 * src_in) if src_in else 0:.2f} mm): CarbonFiberScale {scale:.3f}, the "
                           f"inside's UV0 at {carbon[True]:.0f} a metre")
    counts = Counter()
    grain = {}                  # SOURCE_FIRST: (FM2023 material name, FM4 material, density) -> LOD0 triangles
    densities = {}              # source_grain_density per (material, FM4 material): it reads nothing else
    nat = _newer_native()
    if SOURCE_FIRST and nat and nat.workers() > 1:
        # the grain measures (a normal map's FFT each, numpy) side by side on the cores before the loop asks for them one
        # by one: each its own texture, the same values (_SOURCE_MEASURES keeps them)
        want = []
        for (part, mat, sw, mesh), (levels, tris) in pieces.lists.items():
            if mat in dens and 0 in levels and mat in FM4_GRAIN_CYCLES:
                for m in {id(t.src): t.src for t in tris}.values():
                    path = m.eff.get(PARAM_NORMAL_TEXTURE, (None, None))[1]
                    if ("grain", path) not in _SOURCE_MEASURES and path not in want:
                        want.append(path)
        texs = [_source_texture(path) for path in want]         # read one after another (one zip file handle)
        got = list(nat.pool().map(lambda tx: None if tx is None else grain_cycles(*tx), texs))
        for path, g in zip(want, got):
            _SOURCE_MEASURES[("grain", path)] = g
    for (part, mat, sw, mesh), (levels, tris) in pieces.lists.items():
        if mat in dens and 0 in levels:
            for t in tris:
                d = None
                if SOURCE_FIRST:
                    dk = (id(t.src), mat)
                    if dk not in densities:
                        densities[dk] = (t.src, source_grain_density(t.src, mat))
                    d = densities[dk][1]
                if d is not None:
                    key = (t.src.name, mat, round(d, 1))
                    grain[key] = grain.get(key, 0) + 1
                t.uv1 = box_uv(t, dens[mat] if d is None else d)
            counts[mat] += len(tris)
        elif mat in CARBON_WEAVES:
            for t in tris:
                if t.uv is None:
                    t.uv = box_uv(t, carbon[is_cockpit_part(part)])
            counts[mat] += len(tris)
    report["detail maps"] = (", ".join(f"{m} UV1 {d:.0f} per metre" for m, d in dens.items()) +
                             f", carbon_fiber UV0 {carbon[True]:.0f} inside / {carbon[False]:.0f} outside (the "
                             f"donor's); triangles: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())) +
                             source_note)
    if SOURCE_FIRST:
        report["detail maps (source)"] = (
            "FM2023's grain size (its normal map's frequency x PARAM_UV_SCALE over set 1, 2 a metre) in FM4's map: " +
            (", ".join(f"{n} {m} {d} a metre ({k})" for (n, m, d), k in sorted(grain.items())) or "none") +
            "; the rest at the donor's density")


def _clip(poly, axis, bound, keep_above):
    """Sutherland-Hodgman: the polygon's part with uv[axis] >= bound (keep_above) or <= bound.  A vertex is
    (position, normal, ao, uv)."""
    out = []

    def inside(v):
        return v[3][axis] >= bound if keep_above else v[3][axis] <= bound
    for i, cur in enumerate(poly):
        prev = poly[i - 1]
        if inside(cur):
            if not inside(prev):
                out.append(_cut(prev, cur, axis, bound))
            out.append(cur)
        elif inside(prev):
            out.append(_cut(prev, cur, axis, bound))
    return out


def _cut(a, b, axis, bound):
    s = (bound - a[3][axis]) / (b[3][axis] - a[3][axis])
    return tuple(tuple(x + (y - x) * s for x, y in zip(ea, eb)) for ea, eb in zip(a, b))


def split_by_grid(t, su, sv, max_cells=TILE_MAX_CELLS):
    """[(corners, cell u, cell v)] of a triangle cut along the integer lines of its scaled UV0 (u x su,
    v x sv): each corner (position, normal, (ao,), uv), the pieces fanned into triangles; None when it spans
    more than TILE_MAX_CELLS cells."""
    verts = [(t.p[i], t.n[i], (t.ao[i] if t.ao else 1.0,), (t.uv0[i][0] * su, t.uv0[i][1] * sv))
             for i in range(3)]
    us, vs = [v[3][0] for v in verts], [v[3][1] for v in verts]
    i0, i1 = math.floor(min(us)), math.ceil(max(us))
    j0, j1 = math.floor(min(vs)), math.ceil(max(vs))
    if (i1 - i0) * (j1 - j0) > max_cells:
        return None
    out = []
    for i in range(i0, max(i1, i0 + 1)):
        for j in range(j0, max(j1, j0 + 1)):
            poly = verts
            for axis, bound, above in ((0, i, True), (0, i + 1, False), (1, j, True), (1, j + 1, False)):
                poly = _clip(poly, axis, bound, above)
                if len(poly) < 3:
                    break
            for k in range(1, len(poly) - 1):
                out.append(((poly[0], poly[k], poly[k + 1]), i, j))
    return out


def bake_tiles(pieces, atlas, tex, report):
    """FM2023's stitches and perforation as repeating pictures: one repeat of the picture in the sheet
    (reduced to DECAL_MAX_DENSITY), each LOD0 triangle cut along the repeats, the pieces' UV0 on the
    picture.  Stitches on `badge` (cut out, as FM2023's: the leather shows between them); perforated
    leather keeps its FM4 material, the picture under its grain."""
    counts = Counter()
    for key, (levels, tris) in list(pieces.lists.items()):
        part, mat4, sw, mesh = key
        if 0 not in levels or not tris or tris[0].uv0 is None:
            continue
        src = tris[0].src
        kind = tile_kind(src)
        if not kind:
            continue
        eff = src.eff
        su, sv = (eff[h][1] if eff.get(h, (None,))[0] == 2 else 1.0 for h in PARAM_UV_SCALE)
        if kind in ("stitch", "pattern"):
            style = decal_style(src, "label")
        else:
            style = ("perforated", eff[modelbin.PARAM_BASE_TEXTURE][1], None, None,
                     tuple(round(v, 5) for v in label_tint(eff)), False)
        size = decal_size(tex, style)
        if size is None:
            continue
        tw, th = size
        uv_area = sum(abs((t.uv0[1][0] - t.uv0[0][0]) * (t.uv0[2][1] - t.uv0[0][1]) -
                          (t.uv0[2][0] - t.uv0[0][0]) * (t.uv0[1][1] - t.uv0[0][1])) / 2 for t in tris)
        area = sum(t.area for t in tris)
        dens = math.sqrt(uv_area * su * sv * tw * th / area) if area > 1e-9 else 0.0
        f = 1
        while dens / f > DECAL_MAX_DENSITY and min(tw, th) / (2 * f) >= 8:
            f *= 2
        # one repeat at most TILE_MAX_SIDE texels a side: the 2023 Lotus Emira's seat perforation kept its whole 1024
        # picture (under DECAL_MAX_DENSITY), the interior sheet's full size
        while max(tw, th) / f > TILE_MAX_SIDE:
            f *= 2
        # a stitch seam runs along U for hundreds of repeats: the picture holds `rep` repeats side by side
        # (up to TILE_STRIP texels), so the seam is cut every `rep` repeats instead of every one
        rep = max(1, min(32, TILE_STRIP // -(-tw // f))) if kind == "stitch" else 1

        def make(s=style, f=f, rep=rep):
            w0, h0, pix = decal_pixels(tex, s, (0, 0, tw, th), f)
            rows = [bytes(pix[r * w0 * 4:(r + 1) * w0 * 4]) * rep for r in range(h0)]
            return w0 * rep, h0, b"".join(rows)
        # a repeat that finds no room in the interior sheet is taken smaller (a failed place leaves the sheet as it
        # was): a stitch strip holds half as many repeats (the seam cut twice as often, the same picture), any other
        # picture is halved.  An open car's seat perforation (a 512 repeat) and seams (512-wide strips) came last into
        # a sheet the dial faces and door tags had filled.  A car whose repeats all fit is built as before
        while True:
            try:
                x, y, w, h = atlas.place(("tile", style, f, rep), make, sheet="interior")
                break
            except ConvError as e:
                if "has no room" not in str(e) or (rep == 1 and min(tw, th) / (2 * f) < (8 if kind == "stitch" else 32)):
                    raise
                if rep > 1:
                    rep //= 2
                    counts[f"{src.name} ({rep} repeats a strip: no room for more)"] += 1
                else:
                    f *= 2
                    counts[f"{src.name} (repeat at 1/{f}: no room for a larger one)"] += 1

                def make(s=style, f=f, rep=rep):
                    w0, h0, pix = decal_pixels(tex, s, (0, 0, tw, th), f)
                    rows = [bytes(pix[r * w0 * 4:(r + 1) * w0 * 4]) * rep for r in range(h0)]
                    return w0 * rep, h0, b"".join(rows)
        out, kept = [], []
        for t in tris:
            got = split_by_grid(t, su / rep, sv, TILE_PATTERN_CELLS if kind == "pattern" else TILE_MAX_CELLS)
            if got is None:
                kept.append(t)
                continue
            for corners, i, j in got:
                g = Tri(tuple(c[0] for c in corners), t.src, tuple(c[2][0] for c in corners) if t.ao else None)
                if g.fn is None or g.area < 1e-10:
                    continue
                g.n = [norm(c[1]) or g.fn for c in corners]
                g.uv = tuple(((x + 0.5 + min(1.0, max(0.0, c[3][0] - i)) * (w - 1)) / atlas.size,
                              (y + 0.5 + min(1.0, max(0.0, c[3][1] - j)) * (h - 1)) / atlas.size) for c in corners)
                out.append(g)
        mat_new = "badge" if kind in ("stitch", "pattern") else mat4
        pieces.lists[key][1] = kept
        pieces.put(part, mat_new, sw, (mesh, "tile"), [0], out)
        counts[f"{src.name} ({kind}, {mat_new})"] += len(out)
        if kept:
            counts[f"{src.name} (left as it was: over {TILE_MAX_CELLS} repeats)"] += len(kept)
        counts["source triangles"] += len(tris)
    report["interior repeating pictures"] = ", ".join(f"{k} {v}" for k, v in sorted(counts.items()))


def cockpit_material(mat):
    """(FM4 cockpit material, swatch RGBA) of an FM2023 interior material in the cockpit file (LOD0), or None
    to use fm4_material's.  FM4's cockpits use their own materials, never `interior` (the R8: plastic,
    bump_plastic, leather, bump_leather, bump_stitching, cloth, metal, chrome, rubber, badge, gauge_emissive,
    headliner, ...; `interior` is its LOD1-5 cabin seen from outside).  On `interior` the NSX's cockpit drew
    near-black.  FM2023's own colours, alpha as the
    R8's cockpit texels have it (mean: plastic / leather / chrome / headliner 0, metal 55, carbon 91,
    gauge_emissive 78)."""
    fam, n, b, col = mat.family, mat.name.lower(), mat.base.lower(), mat.colour

    def sw(alpha, default=(40, 40, 40)):
        return tuple(col or default) + (alpha,)
    if fam in ("emitter", "reflector"):
        return "gauge_emissive", sw(78, (200, 200, 200))
    if fam == "label":
        return "badge", sw(0, (64, 64, 64))
    if fam == "carbon":
        return ("carbon_fiber2" if carbon_matte(mat) else "carbon_fiber"), CARBON[:3] + (91,)
    if fam == "chrome" or (fam == "metal" and col and _luma(col) > 180):
        return "chrome", sw(0, (205, 205, 210))
    if fam == "metal":
        return "metal", sw(55, (120, 120, 120))
    # grained surfaces on FM4's bump materials (their detail maps over UV1, project_details): every FM2023
    # leather has a grain normal map (lambskin, bull leather, perforated suede), and so do its plastics but
    # the `smooth` ones (plastic_fine_sand_grain, fine, pyramid)
    base_tex = (mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, ""))[1] or "").lower()
    if fam == "leather":
        return "bump_leather", sw(0)
    if "stitch" in n:
        return "bump_stitching", sw(0)
    if fam == "fabric":
        return "cloth", sw(0)
    if fam == "rubber":
        return "rubber", sw(0)
    if fam == "standard":
        if "\\metal\\" in b or "metal" in n:
            return "metal", sw(55, (120, 120, 120))
        if "\\plastic\\" in b and base_tex and "smooth" not in base_tex:
            return "bump_plastic", sw(0)
        return ("bump_plastic" if "textured" in n else "plastic"), sw(0)
    return None


def grille_pattern(mat):
    """'hexagon' when an FM2023 grille material's textures are a hexagon pattern (ptn_grillhexagon_*), else None."""
    names = " ".join((v[1] or "").lower() for v in mat.eff.values() if v[0] == 6)
    return "hexagon" if ("hexagon" in names or "honeycomb" in names) else None


GRILLE_BACKING = 0.008      # metres: a solid grille's black copy behind FM4's cut-out honeycomb (registry solid_grilles)
GRILLE_SKIRT = 0.06         # metres: a grille_backing grille's walls straight back from its outline


def grille_solid(mat):
    """True for an FM2023 grille drawn solid: its alpha mask a flat white texture, the pattern only in its normal and
    roughness maps (a rear bumper's honeycomb, ptn_grillhexagon_049 over flat_texture_white)."""
    a = (mat.eff or {}).get(PARAM_ALPHA_TEXTURE, (None, None))[1]
    return bool(a) and "flat_texture_white" in a.lower()


def white_emitter(mat):
    """True for an FM2023 lamp whose emissive colour (EMISSIVE_TINT) is white: every channel over 0.9 (the tail lamps'
    are red, (0.58, 0.0015, 0.0015)); or, with no emissive colour of its own, on the reversing lamp's light channel
    (LIGHT_CHANNEL 1: the Emira's reversing lamp, its tail lamps 69; a later car's reversing lamp
    `lbk_standardch1_026_custom_Reverse` has no colour, its brake lamps 69, turn and fog lamps 71).  A lamp on the brake
    channel 69 is a brake lamp whatever its colour: an open car's round tail lamps have white-emitting brake rings under
    red lenses."""
    if mat.eff.get(LIGHT_CHANNEL, (None, None))[1] == 69:
        return False
    if FH5_REVERSE_CHANNEL and mat.eff.get(LIGHT_CHANNEL, (None, None))[1] == 1:
        return True
    t = mat.eff.get(EMISSIVE_TINT, (None, None))
    if t[0] is None:
        ch = mat.eff.get(LIGHT_CHANNEL, (None, None))
        return ch[0] is not None and ch[1] == 1
    return t[0] in (0, 1) and all(v > 0.9 for v in t[1][:3])


def clear_tint(mat):
    """True for a glass whose own tint (GLASS_TINT) is clear: every channel over 0.9."""
    t = mat.eff.get(GLASS_TINT, (None, None))
    return t[0] in (0, 1) and all(v > 0.9 for v in t[1][:3])


def fm4_material(mat, part, lod, interior, clear_marker=False):
    """(FM4 material, swatch RGBA) of an FM2023 material on an FM4 part, or None (not drawn in FM4)."""
    fam, n, col = mat.family, mat.name.lower(), mat.colour
    rgba = (tuple(col) + (255,)) if col else None
    tail = "_lod0" if lod == 0 else ""
    if interior and lod == 0:
        if is_dash_screen(mat):
            return "digital_gauge", (0, 0, 0, 255)
        if fam == "glass" and part == "interior" and "defros" not in n:
            # clear covers on the cockpit's `interior` part (the NSX's cluster glass): FM4's `glass`.  All 261
            # FM4 disc cockpits whose `interior` has glass use `glass` there, never `window` (157 of them over a
            # digital_gauge; `window` only on glassF / LF / RF / LM / RM and lexan parts); so does Horizon's
            # Aventador J, whose dash shows.  On `window` the cockpit drew the cover opaque near-black (vertex
            # colour x 0.001, alpha 1) over the NSX's dash screen: F10 frame-15375, screen draw 655 hidden by the
            # cover's draws 841-842
            return "glass", CLEAR
        got = cockpit_material(mat)
        if got is not None:
            return got
    if fam == "paint":
        if n in STRIPE_MATERIALS:
            # the paint shader shows the sheet's own colour where its alpha is 1 (an opaque cell), the car's paint where 0
            return "body", STRIPE_RGBA
        return "body", PAINT
    if fam in ("nodraw", "blur", "plate") or unset_sticker(mat):
        return None
    if fam == "under":
        return "undercarriage", rgba or (67, 67, 67, 255)
    if fam == "blackhole":
        return ("black_glass" if "glass" in n else "black"), (0, 0, 0, 255)
    if mat.wires:
        # the heater's wires cut out of FM2023's quads (defrost_wires; registry
        # defrost_wires): FM4's own heater material, in FM2023's copper (the
        # 2023 Lotus Emira (135, 81, 32); FM4's Cayman R '12 (164, 77, 32)).
        return "defrost_lines", rgba or (164, 77, 32, 255)
    if fam == "glass" or (fam == "label" and "defros" in n):
        if "defros" in n:
            # FM2023's rear-window heater is a few quads whose wires are only in its picture's alpha; FM4's own is the
            # wires as thin geometry on one copper texel (the Cayman R '12: 678 vertices), and FM4 has no cut-out glass
            # decal: on one texel the quads drew a black panel under the rear glass (the 2015 Cayman GTS; the NSX's
            # too), so it is left out
            return None
        if part in HEAD_PARTS:
            return "glass", CLEAR
        if LIT_TAIL_GLASS and part in TAIL_PARTS and mat.eff.get(LIGHT_CHANNEL, (None, None))[1] == 69 and \
                mat.eff.get(EMISSIVE_TINT, (None, None))[0] in (0, 1):
            # registry lit_tail_glass: a lens lit on the brake channel is the lamp itself (LIT_TAIL_GLASS)
            return "tail_light" + tail, LAMP_RED
        if "colored" in n and part not in TAIL_PARTS and part != "bumperRa" and clear_tint(mat):
            # a lens named "colored" whose own tint is
            # clear (the 2017 Alpine A110's fender side
            # markers: clear lenses over an amber bulb)
            return "detail_glass_clear", CLEAR
        if "colored" in n:
            return "detail_glass_red", LENS_RED
        if part in TAIL_PARTS:
            # a tail lamp's lens takes its own red (the glass tint GLASS_TINT: the Cayman
            # GTS's gls_red (1, 0.045, 0.003) and its smoked red pattern lens (0.305,
            # 0.003, 0.0006), linear) on FM4's detail_glass_red, as FM4's own Cayman R
            # '12 has its tail lamps; clear covers stay clear (amber, green over a tenth
            # of the red: an indicator lens of (1, 0.22, 0.01), detail_glass_amber)
            t = mat.eff.get(GLASS_TINT, (None, None))
            if t[0] in (0, 1) and t[1][0] > 0.15 and t[1][2] < 0.3 * t[1][0] and t[1][1] < 0.5 * t[1][0]:
                lens = "detail_glass_red" if t[1][1] < 0.1 * t[1][0] else "detail_glass_amber"
                return lens, tuple(_srgb(v) for v in t[1][:3]) + (255,)
            return "detail_glass_clear", CLEAR
        if "gls_ml" in n:
            return ("detail_glass_red", LENS_RED) if part == "bumperRa" else ("detail_glass_amber", LENS_AMBER)
        return "window", CLEAR
    if fam in ("emitter", "reflector"):
        if interior:
            return "interior", interior_lift(rgba or (200, 200, 200, 255))
        if part in HEAD_PARTS:
            return ("head_light", LAMP) if fam == "emitter" else ("textured_reflector", (205, 205, 210, 255))
        if part in TAIL_PARTS:
            if fam == "emitter" and REVERSE_LIGHTS and white_emitter(mat):
                # a white lamp among the tail lamps is the reversing lamp: FM4's
                # reverse_light, lit by the game's reverse amount (the donor Evora's own on
                # `body`, reverse_light_lod0 / reverse_light). The 2023 Lotus Emira's diffuser
                # lamp (taillightC_a, emissive (1, 1, 1) under clear glass) drew tail-lamp red
                return "reverse_light" + tail, LAMP
            if fam == "emitter" and mat.eff.get(LIGHT_CHANNEL, (None, None))[1] in UNLIT_LAMP_CHANNELS:
                # a fog or turn lamp: red and unlit, as the rear side markers (registry unlit_lamp_channels)
                return "textured_reflector", LENS_RED
            return ("tail_light" + tail, LAMP_RED) if fam == "emitter" else ("textured_reflector", (205, 205, 210, 255))
        if clear_marker:
            # side-marker pieces behind clear lenses (registry clear_marker_files: the A110's fender markers): silver,
            # as FM4's own reflectors (they had drawn amber, the default for a side lamp)
            return "textured_reflector", (205, 205, 210, 255)
        return "textured_reflector", (LENS_RED if part == "bumperRa" else LENS_AMBER)
    if fam == "mirror":
        # FM4's mirror materials show the rear view through the glass's UV0 (MIRRORS, build_models); the side from
        # the part first: the 2015 Cayman GTS's right mirror glass is named mirrorleft too
        if part == "mirrorL":
            return "mirrorLeft", (215, 215, 220, 255)
        if part == "mirrorR":
            return "mirrorRight", (215, 215, 220, 255)
        if "left" in n:
            return "mirrorLeft", (215, 215, 220, 255)
        if "right" in n:
            return "mirrorRight", (215, 215, 220, 255)
        if lod == 0 and ("center" in n or "centre" in n or "middle" in n):
            return "mirrorMiddle", (215, 215, 220, 255)       # the rear-view mirror (the R8's: on `interior`)
        if lod == 0 and interior:
            # a mirror inside the car is the rear-view, whatever its name (the 2017 Alpine A110's `fabric_006`: on
            # chrome it drew black)
            return "mirrorMiddle", (215, 215, 220, 255)
        return "chrome", (215, 215, 220, 255)
    if fam == "screen":
        return "black_glass", (8, 8, 10, 255)
    if fam == "carbon":
        return ("carbon_fiber2" if carbon_matte(mat) else "carbon_fiber"), CARBON
    if fam == "wheelpaint":
        return "matte_colors", RIM_SILVER
    if fam == "interiorlod":
        return "interior", interior_lift((86, 52, 30, 255))     # the NSX cabin's tan leather, on average
    if interior:
        if fam == "chrome" or (fam == "metal" and col and _luma(col) > 180):
            return "chrome", rgba
        return "interior", interior_lift(rgba or (40, 40, 40, 255))
    if fam == "label":
        return "black", rgba or (30, 30, 30, 255)
    if fam == "grille":
        # FM4's tiling grilles over UV0 (Shared.zip): grille1_alpha a diamond mesh, grille2_alpha a honeycomb
        # [V: the textures].  FM2023's pattern is in its grille textures' names (ptn_grillhexagon_001 on the NSX
        # and others; the NSX had the diamond mesh until the player saw FM2023's hexagons).
        # build_models gives these triangles their UV0 (grille_uv).  As a flat colour a grille drew a solid black
        # slab
        return ("grille2_alpha" if grille_pattern(mat) == "hexagon" else "grille1_alpha"), (16, 16, 17, 255)
    if fam == "chrome" or (fam == "metal" and col and _luma(col) > 180):
        # polished metal: FM4's reflective chrome (FM2023's aluminium nose bar read as a flat white strip)
        return "chrome", (205, 205, 210, 255)
    if fam == "rubber":
        return "rubber_trim", rgba or (37, 37, 37, 255)
    if rgba is None:
        rgba = (30, 30, 30, 255)
    # a dark but clearly coloured finish keeps its colour (the 2017 Alpine A110's tricolour flags, painted-metal
    # pieces in its front grille and at the rear window: red (102, 8, 0) and blue (30, 34, 93), which the near-black
    # rule below drew as gloss black)
    if fam == "metal" or _luma(rgba) >= 40 or max(rgba[:3]) - min(rgba[:3]) >= 40:
        return "matte_colors", rgba
    b = mat.base.lower()
    if "\\plastic\\" in b or "\\paint\\" in b:
        r = source_roughness(mat)
        if r is not None and r >= PLASTIC_MATTE_FROM:
            return "matte_colors", rgba        # SOURCE_FIRST: a plastic FM2023 draws matte (PLASTIC_MATTE_FROM)
        return "black_glass", rgba             # gloss black plastic / paint: FM4's opaque glossy black
    return "black", rgba


# ----------------------------------------------------------------------------------------------
# FM2023 geometry in FM4 space

def vsub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def norm(a):
    l = math.sqrt(dot(a, a))
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-20 else None


class Tri:
    """One triangle in FM4 model space: corners in FM4's front-face order, per-corner normals, its source
    material, the FM4 material and swatch, the face normal and area."""
    __slots__ = ("p", "n", "src", "mat", "swatch", "fn", "area", "ao", "uv", "uv0", "uv1", "liv", "dmg")

    def __init__(self, p, src, ao=None):
        self.p, self.src, self.ao = p, src, ao
        self.dmg = None                  # per-corner damage-morph offset (FM2023's MBuf, FM4 axes, metres), else None
        self.uv = None                   # per-corner UV0 (a tiling material such as grille1_alpha, the paint's
                                         # livery layout), else the swatch
        self.uv1 = None                  # per-corner UV1 (FM4's cockpit detail maps), else UV1_SCALE's projection
        self.uv0 = None                  # FM2023's own UV0 per corner (screens, mirrors, decals), in this Tri's order
        self.liv = None                  # FM2023's livery layout (LIVERY_UVSET) per corner: outside paint only
        c = cross(vsub(p[1], p[0]), vsub(p[2], p[0]))
        l = math.sqrt(dot(c, c))
        self.area = l / 2
        self.fn = (c[0] / l, c[1] / l, c[2] / l) if l > 1e-20 else None
        self.n = None
        self.mat = self.swatch = None

    def centroid(self):
        a, b, c = self.p
        return ((a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3)

    @classmethod
    def made(cls, p, src, ao, area, fn):
        """A Tri whose area and face normal are already known (Source.load's triangles read in C: the same values
        __init__ computes from p)."""
        t = cls.__new__(cls)
        t.p, t.src, t.ao, t.area, t.fn = p, src, ao, area, fn
        t.dmg = t.uv = t.uv1 = t.uv0 = t.liv = t.n = t.mat = t.swatch = None
        return t


_tri_p, _tri_n, _tri_ao, _tri_dmg, _tri_uv, _tri_uv1 = (operator.attrgetter(a) for a in ("p", "n", "ao", "dmg", "uv", "uv1"))


def _key(p):
    return (round(p[0] * 10000), round(p[1] * 10000), round(p[2] * 10000))


def warp_point(p, warp):
    """p moved by a parts_from warp: its pairs' moves, each weighted exp(-|p - c|^2 / sigma^2), normalised."""
    s2 = float(warp["sigma"]) ** 2
    ws = [(math.exp(-((p[0] - c[0]) ** 2 + (p[1] - c[1]) ** 2 + (p[2] - c[2]) ** 2) / s2), c) for c in warp["points"]]
    tot = sum(w for w, _ in ws)
    if tot < 1e-300:
        c = min(warp["points"], key=lambda c: (p[0] - c[0]) ** 2 + (p[1] - c[1]) ** 2 + (p[2] - c[2]) ** 2)
        return (p[0] + c[3], p[1] + c[4], p[2] + c[5])
    return tuple(p[k] + sum(w * c[3 + k] for w, c in ws) / tot for k in range(3))


def _in_polygon(x, y, poly):
    """True when (x, y) lies inside the polygon [[x, y], ...] (even-odd rule)."""
    inside = False
    j = len(poly) - 1
    for i in range(len(poly)):
        (xi, yi), (xj, yj) = poly[i], poly[j]
        if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi) + xi:
            inside = not inside
        j = i
    return inside


def _surface_heights_py(tris, nd, points):
    """For each (x, z) point, the highest y over the triangles (9 floats each, the source's own corner order) whose plan
    holds it (the first face's on a tie), or NaN where none does: barycentric s, t from the first corner, a face whose
    plan determinant |den| is at most 1e-12 never counts; positions rounded to nd decimals first (round(v, nd); None: as
    they are).  The reference of newer_native.surface_heights (fm4newer_surface_heights)."""
    import numpy as np
    P = np.array([round(v, nd) for v in tris] if nd is not None else list(tris), dtype=np.float64).reshape(-1, 3, 3)
    a, b, c = P[:, 0], P[:, 1], P[:, 2]
    v0x, v0z = b[:, 0] - a[:, 0], b[:, 2] - a[:, 2]
    v1x, v1z = c[:, 0] - a[:, 0], c[:, 2] - a[:, 2]
    den = v0x * v1z - v1x * v0z
    ok = np.abs(den) > 1e-12
    den = np.where(ok, den, 1)
    out = []
    for x, z in points:
        px, pz = x - a[:, 0], z - a[:, 2]
        s = (px * v1z - v1x * pz) / den
        t = (v0x * pz - px * v0z) / den
        i = np.flatnonzero(ok & (s >= 0) & (t >= 0) & (s + t <= 1))
        best = float("nan")
        for k, y in enumerate((a[i, 1] + s[i] * (b[i, 1] - a[i, 1]) + t[i] * (c[i, 1] - a[i, 1])).tolist()):
            if k == 0 or y > best:       # the first face's on a tie (0.0 against -0.0)
                best = y
        out.append(best)
    return out


def surface_heights(tris, nd, points):
    """_surface_heights_py's heights, in C when the library is there."""
    nat = _newer_native()
    got = nat.surface_heights(tris, nd, points) if nat else None
    if got is None:
        return _surface_heights_py(tris, nd, points)
    if nat.CHECK:
        nat.check("surface_heights", got, _surface_heights_py(tris, nd, points))
    return got


def surface_grid(tris, g):
    """Registry add_meshes "grid": a flat picture's quad laid over a part's surface, made at conversion time from the
    source's own faces (tris: array('d'), 9 a triangle, the sampled part's LOD0 faces of the grid's materials in the
    source's car space, +z front).  g: {"name", "file", "materials" (Source.load gathers those), "centre": [x, z],
    "width": metres across (x), "v": [v0, v1] (the picture's rows; u runs 0..1 from +x to -x, read from the front),
    "aspect": the picture's height / width (square texels: the grid's length along the surface is (v1 - v0) x width x
    aspect), "counts": [columns, rows] of corners, "lift": metres over the surface, "round": positions rounded to that
    many decimals first (optional), "walk": [half span, steps] (optional, default [0.03, 600])}.

    The rows are spaced along the surface: its profile under x = centre is sampled over centre z +- half span, the arc
    length summed, and the rows' z spread evenly between the two points that length / 2 either side of the centre.  Each
    corner is the surface's height there (the highest face straight above or below) + lift.  Returns P (n, 3, 3) and UV
    (n, 3, 2), two triangles a cell, wound facing up (+y), as an "npz" file's."""
    import numpy as np
    nd = g.get("round")
    W = float(g["width"])
    cx, cz = (float(v) for v in g["centre"])
    lift = float(g["lift"])
    v0, v1 = (float(v) for v in g["v"])
    nx, nz = (int(v) for v in g["counts"])
    half, steps = g.get("walk", (0.03, 600))
    half, steps = float(half), int(steps)
    H = (v1 - v0) * W * float(g["aspect"])
    if nx < 2 or nz < 2 or steps < 1 or not W > 0:
        raise ConvError(f"registry add_meshes grid {g.get('name')}: counts / walk / width out of range")

    def heights(pts):
        ys = surface_heights(tris, nd, pts)
        for (x, z), y in zip(pts, ys):
            if math.isnan(y):
                raise ConvError(f"registry add_meshes grid {g.get('name')}: no {g.get('file')} face under x {x:.4f} "
                                f"z {z:.4f}")
        return ys
    zs = np.linspace(cz - half, cz + half, steps + 1)
    ys = np.array(heights([(cx, float(z)) for z in zs]))
    arc = np.concatenate([[0], np.cumsum(np.hypot(np.diff(zs), np.diff(ys)))])
    mid = np.interp(cz, zs, arc)
    z0, z1 = np.interp(mid - H / 2, arc, zs), np.interp(mid + H / 2, arc, zs)
    cells = [(j, i, z0 + (z1 - z0) * j / (nz - 1), i / (nx - 1)) for j in range(nz) for i in range(nx)]
    pts = [(cx + W / 2 - u * W, float(z)) for _, _, z, u in cells]
    G = np.zeros((nz, nx, 3))
    UV = np.zeros((nz, nx, 2))
    for (j, i, z, u), (x, _), y in zip(cells, pts, heights(pts)):
        G[j, i] = (x, y + lift, z)
        UV[j, i] = (u, v0 + (v1 - v0) * j / (nz - 1))
    P, T = [], []
    for j in range(nz - 1):
        for i in range(nx - 1):
            for q in (((j, i), (j + 1, i), (j, i + 1)), ((j, i + 1), (j + 1, i), (j + 1, i + 1))):
                t = np.array([G[p] for p in q])
                if np.cross(t[1] - t[0], t[2] - t[0])[1] < 0:
                    q = (q[0], q[2], q[1])
                    t = np.array([G[p] for p in q])
                P.append(t)
                T.append([UV[p] for p in q])
    return np.array(P), np.array(T)


class Source:
    """The FM2023 car, read in place: {part file base: [(mesh, levels, [Tri])]} in FM4 space."""

    def __init__(self, zip_path, car, report, lib):
        self.zip = zip_path
        self.lib = lib
        self.files = OrderedDict()
        self.left_out = Counter()
        self.report = report
        self.part_map = {**PARTS, **car.get("part_map", {})}
        self.floor_clear = bool(car.get("floor_clear_wheels"))
        self.floor_footprint = bool(car.get("floor_footprint"))      # floor_footprint
        self.brake_badge_fit = bool(car.get("brake_badge_fit"))      # fit_badge_ink
        self.solid_grilles = bool(car.get("solid_grilles"))          # grille_solid, GRILLE_BACKING
        self.angle_normals = bool(car.get("angle_normals"))          # smooth_normals_subset
        # SOURCE_FIRST: FM2023's own vertex normals on the car's own files (source_mesh_normals; build sets it, FM2023 only)
        self.source_normals = False
        # SOURCE_FIRST: the driver's hip from the skeleton's anchor_butt (driver_controls; build sets it)
        self.hip_from_source = False
        self.headroom = None             # the roof over the built hip (driver_controls), metres
        self.wheel_badge_masks = bool(car.get("wheel_badge_masks"))
        self.wheel_tint_badges = bool(car.get("wheel_tint_badges"))     # emblem_picture mask_only
        self.brakes_on_axle = bool(car.get("brakes_on_axle"))           # build_brakes
        # calliper decals are baked by default; a car built
        # with flat ones sets brake_labels / brake_decals false
        self.brake_labels = bool(car.get("brake_labels", True))         # build_brakes
        self.brake_decals = bool(car.get("brake_decals", True))         # build_brakes
        # registry "brake_badge_fixes" (default true): calliper badges whose UVs sit whole tiles off 0..1 moved
        # back, a badge using part of a shared sheet cropped to it, tall pictures fitted, the car's own textures
        # read, a label in its own colour, and short letters inside a name kept (badge_picture, badge_texture:
        # the front-engine GT's and the V12 hypercar's callipers); the cars built before set it false
        self.brake_badge_fixes = bool(car.get("brake_badge_fixes", True))
        self.exhaust_points = car.get("exhaust_points")                 # backfire_points
        # the generated tyre-placement ring at the wheel edge's front when it reaches in front of the face plane (build_wheel)
        self.wheel_edge_ring = bool(car.get("wheel_edge_ring", True))
        self.wheel_paint_mix = bool(car.get("wheel_paint_mix"))
        self.wheel_colours = {k.lower(): tuple(v) for k, v in (car.get("wheel_colours") or {}).items()}
        self.wheel_metal_colours = {k.lower(): tuple(v) for k, v in (car.get("wheel_metal_colours") or {}).items()}
        # registry wheel_paint_materials {FM2023 wheel material: [r, g, b]} and wheel_lip_material (build_wheel)
        self.wheel_paint_materials = {k.lower(): tuple(v) for k, v in (car.get("wheel_paint_materials") or {}).items()}
        self.wheel_lip_material = (car.get("wheel_lip_material") or "lip").lower()
        # registry wheel_carbon_weave {"materials": [FM2023 wheel materials], "rgb": [[r, g, b], [r, g, b]], "texels": n,
        # "why"}: a carbon wheel's carbon drawn as a woven picture on FM4's `rim` (build_wheel, WHEEL_WEAVE_TEXELS)
        self.wheel_carbon_weave = car.get("wheel_carbon_weave")
        # registry brake_ground_skip [calliper material]: never the ground a calliper decal is painted on (badge_ground) - a
        # rivet beside a screw head took the screw's silver and drew as a grey square on the paint; unset, none
        self.brake_ground_skip = frozenset(n.lower() for n in (car.get("brake_ground_skip") or []))
        # registry wheel_stickers: a wheel's livery stickers (its picture under the sticker parameter) drawn as pictures on
        # `wheel_emblem`, as build_brakes reads a calliper's; registry wheel_picture_size: the wheel pictures' size (texels)
        # in place of WHEEL_PICTURE / _SMALL (build_wheel); unset, as before
        self.wheel_stickers = bool(car.get("wheel_stickers"))
        self.wheel_picture_size = car.get("wheel_picture_size")
        # registry wheel_zones [{"material": a wheel material, "r": [r0, r1] (the source wheel's units, its lip at 0.140),
        # "fm4": FM4 wheel material, "rgb": [r, g, b] or [r, g, b, a] (the swatch's alpha, 0 when not given: `rim`'s
        # shader takes the rim tint at alpha 0 only), "levels": "0" (optional: those levels only; a barrel material's LOD1
        # span sets the wheel's head floats), "why"}]: the material's triangles whose radial middle lies in the band
        # take that finish (build_wheel) - a hub cap and a beauty ring with the painted wheel between them on a wheel the
        # source models as one cover.  Unset, no wheel changes.  wheel_fills' "rgb" the same
        self.wheel_zones = car.get("wheel_zones") or []
        self.wheel_fills = car.get("wheel_fills") or []                  # build_wheel: flat rings behind a cover's holes
        self.entry = car
        # an FM7 zip's model files as one virtual file per part (fm7src.Reader; build sets it), else the zip's own files
        self.reader = None
        self.clear_marker_files = {f.lower() for f in car.get("clear_marker_files", [])}   # fm4_material
        self.own_parts = set(car.get("part_map", {}))
        # registry "material_overrides": [{"files": [FM2023 part file bases], "materials": [FM2023
        # material names], "fm4": FM4 material, "rgba": texel}] - a finish other
        # than FM2023's (the 2015 Cayman GTS's gloss-black trim package as FM4's satin plastic2)
        self.material_overrides = {(f.lower(), m.lower()): (o["fm4"], tuple(o["rgba"]))
                                   for o in car.get("material_overrides", []) for f in o["files"] for m in o["materials"]}
        # analog needles (registry "gauges"): their meshes, by the bone each turns on, stay out of `interior`
        self.needle_bones = {g["bone"] for g in (car.get("gauges") or {}).values()}
        # registry "moving_parts" (fm23rig.py): the meshes on these bones become FM4 parts of their own, at every LOD: FM4's
        # own moving parts are in the lower-LOD file too (the MP4-12C's winga_arm, the Chevelle's hooda_vent), and a part
        # only in _lod0 / _cockpit never followed its bone (in game)
        moving = car.get("moving_parts") or {}
        self.bone_parts = {b: p for g in moving.get("groups", []) for b, p in g["parts"].items()}
        self.bone_parts.update(moving.get("fixed_parts", {}))
        self.moving_lod1 = bool(moving.get("lod1_copies"))
        self.mesh_part = {}              # (file base, mesh index) -> part
        self.skeleton = None             # the model files' bones (every file carries all of them)
        # registry "wheel_paint": [r, g, b] (sRGB) - the wheel's paint and its carbon pieces in one colour on FM4's
        # `rim` (build_wheel)
        self.wheel_paint = tuple(car["wheel_paint"]) if car.get("wheel_paint") else None
        # registry "wheel_rivets": true - the wheel's `detail\screw*` pieces as round pictures (build_wheel); per car,
        # the 2016 NSX's own wheel_badge2 is such a material and it is frozen as it is
        self.wheel_rivets = bool(car.get("wheel_rivets"))
        # registry "outside_labels": false - FM2023 `label` pictures on the outside stay flat (outside_label), as they were
        # when the 2016 NSX (door-jamb tags, rear-quarter "NSX-R" stickers), the 2015 Cayman GTS and the 2017 Alpine A110
        # (a windscreen speaker grille) were frozen
        self.outside_labels = car.get("outside_labels", True)
        # registry "outside_details": true - FM2023's small cut-out details on the outside
        # (screws, rivets, a latch's lock: `detail\screw*`, `detail\detail_*` quads whose
        # shape is only in the alpha) baked as outside decals at every level (outside_detail);
        # drawn flat they were solid squares, black or white (the 2021 AMG ONE's engine-cover
        # latches). Per car: the earlier ports were frozen with them flat
        self.outside_details = bool(car.get("outside_details"))
        # registry "outside_decal_materials": ["file:material"] - other FM2023 outside
        # materials whose shape is only in their alpha mask, baked the same way (cut out on
        # `badge` at every level, the mask's emboss bevel): a port's front lip pads
        # (plastic_ch1 with a lettering mask and normal map: the model's script raised on
        # the centre pad, slanted stripes on the outer two) drew as three solid glossy boxes
        self.outside_decal_materials = {n.lower() for n in car.get("outside_decal_materials", [])}
        # registry "metal_badges": {FM2023 part file base: {"rgb": [r, g, b]}} - a badge whose picture is metal where its rmao
        # map's green is (metal_badges); FM4's paint shader has no metal, so those texels take rgb
        self.metal_badge_cfg = {k.lower(): v for k, v in car.get("metal_badges", {}).items()}
        # registry "paint_badges": false - flat badge plates on the paint keep their own normals and AO (sticker_shading),
        # as when the earlier ports were frozen
        self.paint_badges = car.get("paint_badges", True)
        # registry "off_paint_badges": true - a badge plate whose surface underneath is not paint (a nose emblem
        # on a grille, lettering on a metal engine cover) is cut out on FM4's `badge` (off_paint), as the livery
        # stickers off the paint; on the paint shader its cut-away parts showed the car's paint (black boxes
        # round the lettering); unset, every badge plate stays on the paint shader, as on the frozen cars
        self.off_paint_badges = bool(car.get("off_paint_badges"))
        # registry "forged_carbon": true - FM2023's forged carbon on FM4's badge2 / wood with a picture of its own
        # (forged_parts); without it on FM4's woven carbon_fiber, as the earlier ports
        self.forged_carbon = bool(car.get("forged_carbon"))
        self.forged = {}                 # FM4 material -> an FM2023 forged material (build_models)
        self.forged_files = {}           # file in the car's folder -> its xds (build_models)
        self.matte_carbon = car.get("matte_carbon")   # matte_carbon_parts
        # registry "relief_metals": {"materials": ["file:material", ...], "tone", "relief"} (relief_metal_parts, Source.load)
        self.relief_metals = car.get("relief_metals")
        self.relief_keys = {n.lower() for n in (self.relief_metals or {}).get("materials", [])}
        self.relief_found = set()
        self.slod_patches = {k.lower(): v for k, v in (car.get("slod_patches") or {}).items()}   # slod_patch_region
        self.grille_planar = {n.lower() for n in car.get("grille_planar", [])}                    # build_models grilles
        self.grille_materials = {n.lower() for n in car.get("grille_materials", [])}              # Source.load

        # registry "defrost_wires" (default true): the rear-window defroster as wire geometry (defrost_wires);
        # false leaves it out. The 2023 Lotus Emira's, then the 2016 NSX's and the 2015 Cayman GTS's at the
        # player's ask; the other ports have no defroster, so the default changed none of them
        self.defrost_wires = bool(car.get("defrost_wires", True))
        self.wires_last_cell = bool(car.get("defrost_wires_last_cell"))   # build_models
        # registry "defrost_files" [FM2023 file bases]: an interior window file whose defroster is cut into wires (load);
        # only its defroster meshes are kept, on the part its part_map entry names - its own pane, a second layer of the
        # window's glass, stays out.  A car whose heater FM2023 models on the inner glass only (glassRInt_a)
        self.defrost_files = {f.lower() for f in car.get("defrost_files", [])}
        self.defrost_drop_ends = bool(car.get("defrost_drop_end_wires"))    # defrost_wires drop_ends
        self.dash_screens = {f.lower() for f in car.get("dash_screens", [])}   # part files, see load()
        # registry "dash_dial_faces": true - a cluster material carrying the screen's name (`digitalgauge`) that is a dial
        # face (gaugeface: a base colour and an emissive picture, not a screen shader) bakes as a dial face (gauge_emissive)
        # instead of showing the dash scene; unset, the name decides, as on the frozen cars
        self.dash_dial_faces = bool(car.get("dash_dial_faces"))
        self.wheel_embossed_badges = bool(car.get("wheel_embossed_badges"))   # build_wheel picture_kind
        self.brake_discs = car.get("brake_discs")                             # build_brakes disc_resize
        # registry "caliper_paint": {"material": FM2023 calliper material, "rgb": [r, g, b]} - the callipers in another paint
        # (a car built from a source modelled on optional brakes, its standard callipers another colour)
        self.caliper_paint = car.get("caliper_paint")                         # build_brakes
        self.wheel_mount_depth = car.get("wheel_mount_depth_m")               # build_wheel xmap
        self.wheel_nut_flush = bool(car.get("wheel_nut_flush"))               # build_wheel nut_meshes
        self.grille_backing = {f.lower() for f in car.get("grille_backing", [])}   # build_models, solid_grilles
        self.brakes_inboard = float(car.get("brakes_inboard_m", 0.0))         # build_brakes, build_wheel
        # registry "wheel_rear": {"mount_depth_m": the rear wheel's hub plane behind its outer face, "brakes_inboard_m": the
        # rear corners' own brakes_inboard_m} - the source's rear wheel (*wheelLR) built as a model of its own, FM4's
        # `_rightside` wheel slot, with a loose RearWheel.xml marker that keeps it on the rear axle (build_wheel,
        # fm4\src\game\rear_wheel.cpp); unset, one wheel model on both axles, as before
        self.wheel_rear = car.get("wheel_rear") or None
        self.brakes_inboard_rear = (float(self.wheel_rear.get("brakes_inboard_m", self.brakes_inboard)) if self.wheel_rear
                                    else self.brakes_inboard)                 # build_brakes, the LR / RR corners
        self.brake_badge_moves = {k.lower(): v for k, v in (car.get("brake_badge_moves") or {}).items()}  # build_brakes
        self.hip_offset = car.get("hip_offset_m")                             # driver_controls
        self.shifter_anchor = car.get("shifter_anchor")                       # driver_controls
        # registry "drop_materials" {file base: [material names]}: those meshes of a file left out wherever it is read
        # (the source seats' model-name headrest lettering, a 2-triangle label on its own material)
        self.drop_mats = {(f.lower(), m.lower()) for f, ms in (car.get("drop_materials") or {}).items() for m in ms}
        # registry "drop_pieces" / "add_meshes" (piece_edits): pieces of a part file taken out by a box, and prepared
        # geometry added to one (an option a car variant leaves off, a part of another shape in its place)
        self.drop_pieces = car.get("drop_pieces") or []
        self.add_meshes = car.get("add_meshes") or []
        # add_meshes "grid" (surface_grid): the part file whose LOD0 faces of the named materials Source.load gathers
        # ({file base: [(spec index, material names lower case)]}; self.grid_tris: spec index -> array('d'))
        self.grid_files = defaultdict(list)
        for k, s in enumerate(self.add_meshes):
            if "grid" in s:
                self.grid_files[s["grid"]["file"].lower()].append((k, {n.lower() for n in s["grid"]["materials"]}))
        self.grid_tris = {}
        self.inside_faces = car.get("inside_faces")                           # build_models, inside_face_copies
        # registry "black_insides" (on by default from offer BLACK_INSIDES_FROM_OFFER): build_models, black_inside_copies
        self.black_insides = bool(car.get("black_insides", (car.get("offer") or 0) >= BLACK_INSIDES_FROM_OFFER))
        # registry "parts_from" (load), "material_edits" (edit_materials), "cabin_labels" (add_cabin_labels)
        self.parts_from = car.get("parts_from") or []
        self.replaced = {f.lower() for e in self.parts_from for f in e.get("replace", ())}
        self.material_edits = car.get("material_edits") or []
        # (file, material) of every material_edits entry with a "texture": their UV0 is read at load (a paint-family
        # overlay that the edit turns into a badge needs its own picture mapping; a badge or decal reads it anyway)
        self.edit_uv_keys = {(f.lower(), m.lower()) for e in self.material_edits if e.get("texture")
                             for f in e["files"] for m in e["materials"]}
        self.cabin_labels = car.get("cabin_labels") or []
        self.mats_seen = {}              # (file base, or "<car>/<file base>" for a parts_from file; material) -> Mat
        self.from_files = set()          # the part file bases parts_from loaded (exterior_replace leaves them where they are)
        self.warps = {}                  # parts_from file base -> its warp (load_entries)
        EXTRA_CAR_ZIPS.clear()
        EXTRA_CAR_ZIPS.update({e["source"].lower(): str(Path(zip_path).with_name(e["source"] + ".zip"))
                               for e in self.parts_from})
        # registry "wheel_emblem_uv" (build_wheel)
        self.wheel_emblem_uv = car.get("wheel_emblem_uv")
        # registry "repainted_markings": {FM2023 part file base: {"uv": [u0, u1, v0, v1], "rgb": [r, g, b], "dilate": texels}}
        self.repaint_cfg = {k.lower(): v for k, v in car.get("repainted_markings", {}).items()}
        self.virtual_textures = {}       # game path -> (w, h, RGBA): pictures made here (repainted_markings)
        # registry "own_textures" {game path: a PNG under data\}: pictures of the car's own, read by that path as a library
        # texture is (cabin_labels' mask / base, fabric_tiles' repeat): a manual car's model-name lettering, its dash plaque,
        # its Pepita.  Unset on every other car
        for k, rel in (car.get("own_textures") or {}).items():
            self.virtual_textures[k.lower()] = xds.read_png(DATA / rel)[:3]
        # registry "library_textures" (library_pictures): pictures composed at conversion time from the source game's own
        # library textures (a coloured crest moved onto another crest's layout); unset on every other car
        self.library_cfg = car.get("library_textures") or {}
        if self.library_cfg:
            self.library_pictures()
        self.fabric_tiles = car.get("fabric_tiles") or []                     # edit_materials, bake_tiles
        self.fabric_tile_keys = {(f.lower(), m.lower()) for e in self.fabric_tiles for f in e["files"]
                                 for m in e["materials"]}                     # load: their UV0 read
        self.cabin_meshes = car.get("cabin_meshes") or []                     # add_cabin_meshes
        self.wheel_crest = car.get("wheel_crest")                             # build_wheel
        self.showroom_files = {k.lower() for e in self.parts_from for k, v in e["files"].items()
                               if isinstance(v, dict) and v.get("showroom")}  # load
        self.needles = {}              # bone -> {"tris": [Tri], "pivot": FM4 point, "axes": 3 FM4 directions}
        self.corner_dy = {}              # axle ("F" / "R") -> y added to its wheel / rotor / calliper transforms
        self.corner_dz = {}              # axle -> z added to them (FM2023 space, front +z; wheels_from_height)
        if car.get("wheel_centres_from_height"):
            self.corner_dy, self.corner_dz = self.wheels_from_height(car)
        # The axles: the car data file's wheel transforms (the wheel template's origin
        # is its hub centre; the NSX: front z +1.3153, rear -1.3155, y 0.1988 / 0.2210
        # - wheelbase 2.631 m, the real car's 2.630). The registry's axles were
        # measured off the silhouette (+1.28 / -1.35: 3.5 cm rearward, which left the
        # wheels 2.6 / 4.4 cm behind the arches' centres); they remain the fallback.
        wheels = {k: v["wheel"][1][3][:3] for k, v in self.corners().items() if "wheel" in v}
        if "LF" in wheels and "LR" in wheels:
            fa, ra = wheels["LF"][2], wheels["LR"][2]
            fy, ry = wheels["LF"][1], wheels["LR"][1]
            how = "the car data file's wheel transforms"
        else:
            fa, ra = car["axles_fm2023"]
            fy, ry = car["wheel_y_fm2023"]
            how = "the registry's measured axles"
        self.mid_z = (fa + ra) / 2           # FM2023 axle midpoint (front +z)
        self.wheel_y = fy
        self.axles = (fa, ra, fy, ry, how)
        self.dz = None
        self.dy = None

    def place(self, donor_axle_mid_model_z, donor_wheel_y):
        """FM2023 (front +z) -> FM4 model space (front -z): x kept, z mirrored, the axle midpoint and the
        front wheel centre onto the donor's.  Mirroring one axis reverses the winding."""
        self.dz = donor_axle_mid_model_z + self.mid_z
        self.dy = donor_wheel_y - self.wheel_y
        fa, ra, fy, ry, how = self.axles
        self.report["placement"] = (f"FM4 = (x, y {self.dy:+.3f}, -z {self.dz:+.3f}); FM2023 axles z {fa:+.4f} / "
                                    f"{ra:+.4f} (wheelbase {fa - ra:.3f}), wheel centres y {fy:.4f} / {ry:.4f}, "
                                    f"from {how}; donor axle mid {donor_axle_mid_model_z:+.3f}")

    def bones(self):
        """{name: (position, [3 axis rows])} of the car's skeleton (scene\\<MediaName>_skeleton.modelbin) in FM4
        model space (rows: x, y, -z; row-vector matrices, the rows are the bone's local axes).  The driver's bones
        are the car's own (boneSteeringWheelSpindle, anchor_lefthand / anchor_righthand, anchor_shifter differ
        between the NSX and another car compared); the hub bones are a shared template (equal on both) [V]."""
        out = {}
        for rel, data in modelbin.entries(str(self.zip), ("scene/*_skeleton.modelbin",)):
            for b in modelbin.Model(data).bones:
                w = b["world"]
                out[b["name"]] = ((w[3][0], w[3][1] + self.dy, -w[3][2] + self.dz),
                                  [(w[k][0], w[k][1], -w[k][2]) for k in range(3)])
        return out

    def locators(self):
        """{name: (x, y, z) in FM4 model space} of the car's Locators.xml (FM2023: SceneTransform row 4 is
        the position; e.g. carLocator_steeringWheel, carLocator_seatCamLF - the driver's seat camera)."""
        out = {}
        for _, data in modelbin.entries(str(self.zip), ("Locators.xml",)):
            text = data.decode("utf-8", "replace")
            for m in re.finditer(r'<Name value="([^"]+)"/>\s*<SceneTransform([^>]*)/>', text):
                v = dict(re.findall(r'value\._(\d\d)="(-?[\d.]+)"', m.group(2)))
                x, y, z = float(v["41"]), float(v["42"]), float(v["43"])
                out[m.group(1)] = (x, y + self.dy, -z + self.dz)
        return out

    def texture_slots(self, zip_path=None):
        """{part model base: [texture game path, ...]} from the car's data file (<MediaName>.carbin): each
        scene part's record holds its .modelbin path, then its texture slots (AO, detail, bent normal) as
        u32-length-prefixed game paths [V: acu_nsx_16.carbin; several parts share one AO map: the doors,
        handles and mirrors the fenders', the body rear_a's, the dash family dashpad_a's].  zip_path: another
        car's zip (a parts_from source), else this car's."""
        out, cur = {}, None
        for rel, data in modelbin.entries(str(zip_path or self.zip), ("*.carbin",)):
            if "/" in rel:
                continue
            for m in re.finditer(rb"game:\\media\\[\x20-\x7e]+?\.(?:modelbin|swatchbin)", data, re.I):
                p = m.group(0).decode().lower()
                if m.start() < 4 or struct.unpack_from("<I", data, m.start() - 4)[0] != len(p):
                    continue
                if p.endswith(".modelbin"):
                    cur = p.rsplit("\\", 1)[-1][:-len(".modelbin")]
                    out.setdefault(cur, [])
                elif cur:
                    out[cur].append(p)
        return out

    def part_transforms(self):
        """[(model base, 4x4 rows, bone)] of the car's data file: each scene part's record has its .modelbin
        path, then a row-major 4x4 (translation in the last row, FM2023 car space) and, after a u16, its bone
        as a u32-length name (hubLF, spindleRR, ...) [V: acu_nsx_16.carbin: the wheels' and brakes' corners;
        the right side turned 180 degrees about y]."""
        out = []
        for rel, data in modelbin.entries(str(self.zip), ("*.carbin",)):
            if "/" in rel:
                continue
            for m in re.finditer(rb"game:\\media\\[\x20-\x7e]+?\.modelbin", data, re.I):
                p = m.group(0).decode().lower()
                if m.start() < 4 or struct.unpack_from("<I", data, m.start() - 4)[0] != len(p):
                    continue
                f = struct.unpack_from("<16f", data, m.end())
                ln = struct.unpack_from("<I", data, m.end() + 66)[0]
                bone = data[m.end() + 70:m.end() + 70 + ln].decode("latin1") if ln < 64 else ""
                out.append((p.rsplit("\\", 1)[-1][:-len(".modelbin")], [f[0:4], f[4:8], f[8:12], f[12:16]], bone))
        return out

    def corners(self):
        """{corner (LF, RF, LR, RR): {"wheel": translation, "rotor": rows, "caliper": rows, ...}}, each axle's
        positions moved by corner_dy / corner_dz (wheels_from_height)."""
        out = defaultdict(dict)
        for base, rows, bone in self.part_transforms():
            if "__slod" in base or len(bone) < 2:
                continue
            kind = next((k for k in ("caliper", "rotor", "wheel") if k in base), None)
            if kind:
                d = getattr(self, "corner_dy", {}).get(bone[-1].upper(), 0.0)
                dz = getattr(self, "corner_dz", {}).get(bone[-1].upper(), 0.0)
                if d or dz:
                    rows = rows[:3] + [(rows[3][0], rows[3][1] + d, rows[3][2] + dz, rows[3][3])]
                out[bone[-2:].upper()][kind] = (base, rows)
        return out

    def wheels_from_height(self, car):
        """({axle: y shift}, {axle: z shift}) putting each wheel centre at the ground (the body's top less the real
        car's height, registry "wheel_centres_from_height": {"height_m"}) plus its tyre's radius (the registry's
        Data_Car tyre sizes), then, with {"centre_in_arches": true}, at the centre of its arch (arch_fit).  For a car
        whose data file's wheels do not fit its body: one car's stood 0.20 m above where its arches put them
        (each tyre top 15 cm over the arch edge, the sills on the ground; FM2023 places the wheels from its physics
        at run time), and 8.1 / 2.5 cm forward of its front / rear arch."""
        wh = car["wheel_centres_from_height"]
        dc = (car.get("physics") or {}).get("Data_Car", {})
        try:
            r = {a: dc[f"{w}WheelDiameterIN"] * 0.0127 + dc[f"{w}TireWidthMM"] / 1000 * dc[f"{w}TireAspect"] / 100
                 for a, w in (("F", "Front"), ("R", "Rear"))}
        except KeyError as e:
            raise ConvError(f"wheel_centres_from_height needs the registry's Data_Car tyre sizes ({e})")
        top, body = -1e9, []
        # the outside's files wherever they sit: a car can keep its body and fenders in a shared library folder of its
        # zip (scene/_library/scene/<model family>/Scene/exterior/...)
        for rel, data in modelbin.entries(str(self.zip), ("scene/*.modelbin",)):
            base = rel.lower().rsplit("/", 1)[-1][:-len(".modelbin")]
            if "__slod" in rel.lower() or "/exterior/" not in rel.lower() or LEFT_OUT.search(base):
                continue
            md = modelbin.Model(data)
            for m in md.meshes:
                if "0" in m["levels"] and not modelbin.KIT.search(m["name"]):
                    tris = list(md.triangles(m))
                    top = max([top] + [p[1] for t in tris for p in t])
                    body += tris
        ground = top - wh["height_m"]
        raw = {k[1]: v["wheel"][1][3][:3] for k, v in self.corners().items() if k[0] == "L" and "wheel" in v}
        dy = {a: ground + r[a] - raw[a][1] for a in ("F", "R")}
        dz = {}
        self.report["wheel centres"] = (
            f"from the real height: body top y {top:.4f} - {wh['height_m']} m = ground {ground:.4f}; + tyre radius "
            f"{r['F']:.4f} / {r['R']:.4f} = centres {ground + r['F']:.4f} / {ground + r['R']:.4f} (the data file's "
            f"{raw['F'][1]:.4f} / {raw['R'][1]:.4f}: moved {dy['F']:+.4f} / {dy['R']:+.4f}, rotors and callipers with "
            "them)")
        if wh.get("centre_in_arches"):
            got = []
            for a in ("F", "R"):
                x, y, z = raw[a]
                fz, fy, rad, res, n = arch_fit(body, x, y + dy[a], z)
                dy[a] += fy
                dz[a] = fz
                got.append(f"{'front' if a == 'F' else 'rear'} {fz:+.4f} z, {fy:+.4f} y (arch radius {rad:.4f}, "
                           f"{(rad - r[a]) * 100:.1f} cm round the tyre; worst residual {res:.4f}, {n} edge points)")
            self.report["wheel centres"] += "; centred in their arches: " + ", ".join(got)
        # "raise_m" {"F": m, "R": m}: each axle's wheels raised after that (centring a tyre in its arch's circle leaves the
        # same gap all round, where the real car's tyre sits up in the arch: a port stood 4.5 cm over the maker's
        # height, its tyre tops 4.2-4.6 cm under the arch, the the port's own wheels 1.7-2.0)
        if wh.get("raise_m"):
            for a, v in wh["raise_m"].items():
                dy[a] += float(v)
            self.report["wheel centres"] += "; raised (registry raise_m) " + ", ".join(
                f"{'front' if a == 'F' else 'rear'} {float(v) * 1000:+.1f} mm" for a, v in wh["raise_m"].items())
        # "forward_m" {"F": m, "R": m}: each axle's wheels moved forward in their arches (FM2023 +z) after that, to a side
        # profile's gaps in front of and behind each wheel
        if wh.get("forward_m"):
            for a, v in wh["forward_m"].items():
                dz[a] = dz.get(a, 0.0) + float(v)
            self.report["wheel centres"] += "; moved forward (registry forward_m) " + ", ".join(
                f"{'front' if a == 'F' else 'rear'} {float(v) * 1000:+.1f} mm" for a, v in wh["forward_m"].items())
        return dy, dz

    def ao_maps(self, zip_path=None):
        """({part file base: AO map stem}, {AO map stem: (w, h, grey bytes)}): the car's ambient-occlusion
        maps (Textures\\ao\\swatches\\*.swatchbin, BC4) at their second mip level, and which part uses which.
        zip_path: another car's zip (a parts_from source; its paint maps added to this car's)."""
        maps = {}
        if zip_path is None:
            self.paint_ao = {}
        for rel, data in modelbin.entries(str(zip_path or self.zip), ("textures/ao/*.swatchbin",)):
            mips = modelbin.swatch_info(data)[2]
            w, h, px = modelbin.swatch_rgba(data, level=1 if mips > 1 else 0)
            stem = rel.lower().rsplit("/", 1)[-1][:-len(".swatchbin")]
            maps[stem] = (w, h, px[0::4])
            # for paint: an eighth of the map, each texel the brightest of its 3 x 3 - dark spots a
            # few cm across (the shadow under a badge) drop out, broad occlusion stays. At the full
            # map one paint vertex under a nose badge's shield took the badge's shadow and shaded
            # the large triangles round it dark (the NSX's "dirty seams" were the same: PAINT_AO)
            lw, lh, lpx = modelbin.swatch_rgba(data, level=min(3, max(0, mips - 1)))
            g = lpx[0::4]
            # in C when the library is there (newer_native.max3x3); the loop below the reference
            nat = _newer_native()
            got = nat.max3x3(g, lw, lh) if nat else None
            if got is None or nat.CHECK:
                opened = bytearray(lw * lh)
                for y in range(lh):
                    for x in range(lw):
                        opened[y * lw + x] = max(g[yy * lw + xx] for yy in range(max(0, y - 1), min(lh, y + 2))
                                                 for xx in range(max(0, x - 1), min(lw, x + 2)))
                if got is not None:
                    nat.check("max3x3", got, bytes(opened))
                got = bytes(opened)
            self.paint_ao[stem] = (lw, lh, got)
        uses = {}
        for base, paths in self.texture_slots(zip_path).items():
            ao = next((p for p in paths if "\\textures\\ao\\" in p), None)
            if ao:
                uses[base] = ao.rsplit("\\", 1)[-1][:-len(".swatchbin")]
        return uses, maps

    def model_entries(self, patterns):
        """(relative name, bytes or a modelbin.Model view) of the car zip's model files: FM2023's as they are, an FM7 zip's
        one virtual file per part (fm7src.Reader)."""
        if self.reader is None:
            return modelbin.entries(str(self.zip), patterns)
        return self.reader.entries(str(self.zip), patterns)

    def load(self, kit_bases=()):
        """The stock part files (PARTS) into self.files and the registry's kit part files (kit_bases: FM2023 file
        bases, lower case) into self.kits, both {base: (FM4 part or None, interior, [(mesh, levels, [Tri])])}."""
        ao_uses, ao_maps = self.ao_maps()
        nat = _newer_native()
        with_ao = set()
        tex = None                       # FM2023 pictures (the defroster's wires), opened when needed
        clear_decals = []                # outside lower-detail decals left out (outside_clear_decal)
        details = Counter()              # outside details baked (outside_detail), triangles by file and material
        self.normal_counts = Counter()   # SOURCE_FIRST: meshes / triangles on FM2023's own normals (source_mesh_normals)
        self.kits = OrderedDict()
        self.file_rel = {}               # file key -> the path it was loaded from (same-named files, below)
        from_ao = {}                     # parts_from car -> its (ao_uses, ao_maps)
        for rel, data, ctx in self.load_entries():
            low = rel.lower()
            if "__slod" in low or not low.startswith("scene/"):
                continue
            base = low.rsplit("/", 1)[-1][:-len(".modelbin")]
            interior = "/interior/" in low
            # registry defrost_files: an interior window file's defroster as the outside glass's wires
            # (a parts_from file too: a port takes a donor car's, its source's glass having none)
            defrost_only = base in self.defrost_files
            if defrost_only:
                interior = False
            kit = base in kit_bases
            # registry parts_from: this car's files another car's stand in for are left out (their materials kept to
            # name in material_edits / cabin_labels); the other car's files come after this car's, moved by their
            # translate (the other car's space, metres)
            shift = (0.0, 0.0, 0.0)
            seen_key = base
            if ctx is None and base in self.replaced:
                md = data if isinstance(data, modelbin.Model) else modelbin.Model(data)
                for mid, name in md.materials.items():
                    self.mats_seen[(base, name.lower())] = self.lib.resolve(name, md.material_data[mid])
                self.left_out[base] += 1
                continue
            lin = None                   # a parts_from file's affine map: its 3 x 3 part (rows), shift its translation
            warp = None
            if ctx is not None:
                warp = self.warps.get(base)
                entry, zpath, shift = ctx
                if len(shift) == 3 and not isinstance(shift[0], (int, float)):
                    lin = [tuple(float(v) for v in row[:3]) for row in shift]
                    shift = tuple(float(row[3]) for row in shift)
                seen_key = f"{entry['source'].lower()}/{base}"
                if entry["source"] not in from_ao:
                    from_ao[entry["source"]] = self.ao_maps(zpath)
                kit = False
                self.from_files.add(base)
            # the registry's part_map wins over LEFT_OUT (the NSX's wingcustom_a is its stock spoiler's ends)
            if not kit and LEFT_OUT.search(base) and base not in self.own_parts:
                self.left_out[base] += 1
                continue
            part = None if kit else self.part_map.get(base, "interior" if interior else None)
            if part is None and not kit:
                self.left_out[base] += 1
                continue
            fbase = base                 # the file's own name (its AO map's key)
            # only a file from another path: a reader may yield one path twice on purpose (FH5's PrimaryLights/glassrfl_a,
            # the second the lens a registry add_meshes names), and the second replaced the first before this key existed
            if ctx is None and not kit and base in self.files and self.file_rel.get(base, rel) != rel:
                # a second file of a name already loaded keys as "<folder>/<name>" (registry part_map,
                # file:material keys): the hypercar has Exterior/BumperF/wing_a (the nose's four moving
                # blades) and Exterior/Trunk/wing_a (the rear wing). Under one key the second replaced
                # the first and kept its moving-part map by mesh number: the nose blades were gone and
                # the rear wing's stands moved on their bones. No other port has two files of one name
                base = f"{low.rsplit('/', 2)[-2]}/{fbase}"
                part = self.part_map.get(base, part)
                self.report["same-named files"] = ", ".join(filter(None, (
                    self.report["same-named files"] if "same-named files" in self.report else "", f"{rel} as {base}")))
            md = data if isinstance(data, modelbin.Model) else modelbin.Model(data)
            if ctx is None and not kit and base in self.grid_files:
                # registry add_meshes "grid" (surface_grid): the LOD0 faces it samples, as modelbin reads them (the
                # source's car space, its corner order), whatever the converter keeps of them
                import array
                for k, names in self.grid_files[base]:
                    self.grid_tris[k] = array.array("d", [
                        v for m in md.meshes if "0" in m["levels"] and not modelbin.KIT.search(m["name"])
                        and (md.materials.get(m["material"]) or "").lower() in names
                        for tri in md.triangles(m) for p in tri for v in p])
            self.skeleton = self.skeleton or md.bones
            mats = {mid: self.lib.resolve(name, md.material_data[mid]) for mid, name in md.materials.items()}
            if self.material_edits or self.cabin_labels or any(":" in s["material"] for s in self.add_meshes):
                for mid, name in md.materials.items():
                    self.mats_seen.setdefault((seen_key, name.lower()), mats[mid])
            if base == "gaugecluster_a" or base in self.dash_screens:
                # the cluster's screen by its shader, whatever its name: the 2021 AMG ONE's is `ID03_stitch_001`, which
                # drew plain black_glass with no scene on it.
                # Registry dash_screens: other part files with a screen on the same page (FM2023 draws one page of 1280 x
                # 720 over all a car's screens, each mesh's UVs its own region: the AMG ONE's centre screen in nav_a, canvas
                # x 1043-1276, and the steering wheel's shift lights, x 47-1044 y 584-725)
                for mid, m in list(mats.items()):
                    if self.dash_dial_faces and is_dash_screen(m) and m.family != "screen" and decal_kind(m) == "gauge":
                        mats[mid] = m = Mat(m.name + "_dial", m.base, m.shader, m.family, m.colour, m.eff)
                        self.report["dash dial faces"] = ", ".join(filter(None, (
                            self.report["dash dial faces"] if "dash dial faces" in self.report else "",
                            f"{m.name[:-5]} in {base} (a dial face named as the screen)")))
                    if m.family == "screen" and not is_dash_screen(m):
                        mats[mid] = Mat(DASH_SCREEN, m.base, m.shader, m.family, m.colour, m.eff)
                        self.report["dash screen material"] = ", ".join(filter(None, (
                            self.report["dash screen material"] if "dash screen material" in self.report else "",
                            f"{m.name} in {base}, by its shader")))
            if not interior and self.outside_labels:
                # outside labels with a picture (outside_label): baked as outside badges
                for mid, m in list(mats.items()):
                    if outside_label(m):
                        mats[mid] = Mat(m.name, m.base, m.shader, m.family, m.colour, m.eff)
                        mats[mid].outside = True
            if self.grille_materials:
                # registry grille_materials ["file:material"]: a grille FM2023 draws on another base material (the V12
                # hypercar's rear mesh panels, detail_ch1 with ptn_grillhexagon_019's alpha: as `standard` they drew as solid
                # black panels)
                for mid, m in list(mats.items()):
                    if f"{base}:{m.name}".lower() in self.grille_materials:
                        mats[mid] = Mat(m.name, m.base, m.shader, "grille", m.colour, m.eff)
            if self.relief_keys and not interior:
                # registry relief_metals ["file:material"]: a metal whose pattern is only in its normal map, drawn on badge2
                # (relief_metal_parts; its UV0 read below)
                for mid, m in list(mats.items()):
                    if f"{base}:{m.name}".lower() in self.relief_keys:
                        if m.family != "metal" or m.eff.get(PARAM_NORMAL_TEXTURE, (None,))[0] != 6:
                            raise ConvError(f"registry relief_metals: {base}:{m.name} is no metal with a normal map")
                        mats[mid] = Mat(m.name, m.base, m.shader, m.family, m.colour, m.eff)
                        mats[mid].relief = True
                        self.relief_found.add(f"{base}:{m.name}".lower())
            meshes = []
            # registry slod_patches: FM2023's showroom-level (SLOD) triangles of the named materials round the file's
            # holes, in place of its LOD0's there (slod_holes, slod_keep)
            patch = self.slod_patches.get(base) if ctx is None else None
            file_md, file_mats = md, mats
            todo = [(md, mats, m, None) for m in md.meshes]
            if patch:
                sp_md, near = slod_patch_region(self.zip, base, patch, self.report)
                sp_mats = {mid: self.lib.resolve(name, sp_md.material_data[mid]) for mid, name in sp_md.materials.items()}
                pm = {n.lower() for n in patch["materials"]}
                todo = [(md, mats, m, (lambda tri: not all(near(p) for p in tri))
                         if (md.materials.get(m["material"]) or "").lower() in pm and "0" in m["levels"] else None)
                        for m in md.meshes]
                for sm in sp_md.meshes:
                    if (sp_md.materials.get(sm["material"]) or "").lower() in pm and "S" in sm["levels"]:
                        todo.append((sp_md, sp_mats, dict(sm, levels={"0"}), lambda tri: any(near(p) for p in tri)))
                self.report[f"showroom patch {base}"] = ""
            for md, mats, m, keep in todo:
                lv = {l for l in m["levels"] if l in "012345"}
                if not lv and ctx is not None and base in self.showroom_files and "S" in m["levels"]:
                    # a parts_from file {"showroom": true}: its showroom-only meshes as LOD0 (another car's
                    # pedal box, modelled only for the showroom: a manual car's clutch, brake and throttle pedals)
                    lv = {"0"}
                # a kit file's own meshes carry its kit name (bumperF_race_LOD0); damage_ meshes stay out
                if not lv or (modelbin.KIT.search(m["name"]) and not (kit and "damage_" not in m["name"].lower())):
                    continue
                mat = mats.get(m["material"]) or Mat("?")
                if (base, mat.name.lower()) in self.drop_mats:
                    self.report["drop_materials left out"] = ", ".join(filter(None, (
                        self.report["drop_materials left out"] if "drop_materials left out" in self.report else "",
                        f"{base} {m['name']} {mat.name} ({m['tris']} triangles)")))
                    continue
                if defrost_only and not is_defroster(mat):
                    self.report["defrost_files left out"] = ", ".join(filter(None, (
                        self.report["defrost_files left out"] if "defrost_files left out" in self.report else "",
                        f"{base} {m['name']} {mat.name} ({m['tris']} triangles)")))
                    continue
                if not interior and "0" not in m["levels"] and decal_kind(mat) == "label":
                    # a lower-detail decal FM4 would draw as a solid square (outside_clear_decal: the NSX's sensors)
                    if tex is None:
                        tex = TexCache(self.lib, self.zip)
                    kept = outside_clear_decal(tex, mat, md, m)
                    if kept is not None:
                        # marked, not dropped here: build_models leaves its subsections out but keeps its swatch cell in
                        # place, so every other cell, sheet and model stays as it was
                        clear_decals.append(f"{base} {m['name']} {mat.name} ({kept:.0%} of its quads kept by its mask)")
                        mat = Mat(mat.name, mat.base, mat.shader, mat.family, mat.colour, mat.eff)
                        mat.clear = True
                detail = (self.outside_details and not interior and not kit and not mat.clear
                          and outside_detail(mat) and one_picture(md, m))
                # registry outside_decal_materials: named outright (their UV0 reaches a little past the picture, which
                # bake_decals clips; one_picture's hundredth of slack would leave the centre pad flat)
                detail = detail or (not interior and not kit and not mat.clear
                                    and f"{base}:{mat.name}".lower() in self.outside_decal_materials)
                if detail:
                    mat = Mat(mat.name, mat.base, mat.shader, mat.family, mat.colour, mat.eff)
                    # cut out on `badge` wherever it sits (off_paint): on the paint shader the cut-away corners take the
                    # car's paint, grey squares round the latch screws on the deck's secondary paint
                    mat.outside, mat.off_paint = True, True
                    details[f"{base} {mat.name}"] += m["tris"]
                bone = md.bones[m["bone"]] if 0 <= m["bone"] < len(md.bones) else None
                needle = interior and not kit and bone is not None and bone["name"] in self.needle_bones
                # an FM7 part's AO map is its real file's (fm7src.Reader.real)
                if ctx is not None:
                    f_uses, f_maps = from_ao[ctx[0]["source"]]
                    aomap = f_maps.get(f_uses.get(base, ""))
                    ao_key = None
                else:
                    ao_key = (ao_uses.get(fbase, "") if self.reader is None else
                              ao_uses.get(fbase) or ao_uses.get(self.reader.real.get(fbase, ""), ""))
                    aomap = ao_maps.get(ao_key)
                if aomap and mat.family == "paint":
                    aomap = self.paint_ao.get(ao_key, aomap)
                uvs = md.triangle_uvs(m, AO_UVSET) if aomap else None
                if uvs is not None:
                    with_ao.add(base)
                wires = self.defrost_wires and not interior and "0" in lv and is_defroster(mat)
                screen_set = (0 if is_dash_screen(mat) or mat.family == "mirror"
                              or (interior and (decal_kind(mat) or tile_kind(mat)))
                              or (interior and (base, mat.name.lower()) in self.fabric_tile_keys)
                              or badge_decal(mat) or mat.outside or wires or mat.relief
                              or (base, mat.name.lower()) in self.edit_uv_keys else None)
                if mat.family == "grille":
                    # a grille_materials grille is a detail material: its pattern repeats over UV0 (the V12
                    # hypercar's rear panels: UV0 -4.8..5.0, set 1 0.16..1.94 - one hexagon across a panel on set 1)
                    screen_set = (0 if f"{base}:{mat.name}".lower() in self.grille_materials
                                  else GRILLE_UVSET if md.triangle_uvs(m, GRILLE_UVSET) is not None else 0)
                screen = md.triangle_uvs(m, screen_set) if screen_set is not None else None
                livery = md.triangle_uvs(m, LIVERY_UVSET) if mat.family == "paint" and not interior else None
                morph = md.triangle_morphs(m) if not interior else None
                # SOURCE_FIRST: FM2023's own normals on the car's own files (placed by a translation and the z flip only); a
                # parts_from file (moved by its map or warp) and a mesh without them keep smooth_normals_subset's
                own_n = source_mesh_normals(md, m) if self.source_normals and ctx is None and not needle else None
                if self.source_normals and ctx is None and not needle:
                    self.normal_counts["meshes" if own_n is not None else "meshes recomputed"] += 1
                    if own_n is not None:
                        self.normal_counts["triangles"] += len(own_n[0]) // 9
                        self.normal_counts["triangles turned"] += own_n[1]
                    else:
                        self.normal_counts["triangles recomputed"] += m["count"] // 3
                # the car's own meshes read in C when the library is there (_load_tris_c); the loop below is
                # the reference (and every parts_from file's, moved by its map or warp, and a showroom patch's)
                fast = None
                if nat and ctx is None and keep is None and type(md) is modelbin.Model:
                    fast = _load_tris_c(nat, md, m, mat, self.dy, self.dz, aomap if uvs is not None else None,
                                        screen_set if screen is not None else None, detail,
                                        livery is not None, morph is not None, own_n)
                tris = fast if fast is not None and not nat.CHECK else []
                for ti, tri in enumerate(md.triangles(m) if tris is not fast else ()):
                    if ctx is None:
                        p = [(x, y + self.dy, -z + self.dz) for x, y, z in tri]
                    elif lin is not None:
                        q3 = [tuple(lin[k][0] * x + lin[k][1] * y + lin[k][2] * z + shift[k] for k in range(3))
                              for x, y, z in tri]
                        if warp is not None:
                            q3 = [warp_point(q, warp) for q in q3]
                        p = [(x, y + self.dy, -z + self.dz) for x, y, z in q3]
                    else:
                        p = [(x + shift[0], y + shift[1] + self.dy, -(z + shift[2]) + self.dz) for x, y, z in tri]
                    ao = None
                    if uvs is not None:
                        a = [sample_ao(aomap, u, v) for u, v in next(uvs)]
                        if mat.family == "paint":
                            a = [1.0 - (1.0 - v) * PAINT_AO for v in a]
                        ao = (a[0], a[2], a[1])
                    t = Tri((p[0], p[2], p[1]), mat, ao)
                    if own_n is not None:
                        a_, o_ = own_n[0], 9 * ti
                        t.n = [tuple(a_[o_:o_ + 3]), tuple(a_[o_ + 3:o_ + 6]), tuple(a_[o_ + 6:o_ + 9])]
                    if screen is not None:
                        q = next(screen)
                        t.uv0 = (q[0], q[2], q[1])
                        if detail:
                            # the picture's own repeat (one_picture): FM2023 maps some details one tile off (the AMG ONE's
                            # nose rivets, u -0.78..-0.22), which clip_to_picture would cut away whole
                            fu = math.floor(sum(c[0] for c in q) / 3)
                            fv = math.floor(sum(c[1] for c in q) / 3)
                            t.uv0 = tuple((c[0] - fu, c[1] - fv) for c in t.uv0)
                    if livery is not None:
                        q = next(livery)
                        t.liv = (q[0], q[2], q[1])
                    if morph is not None:
                        q = next(morph)
                        if any(c for d in q for c in d):
                            if lin is not None:
                                q = tuple(tuple(lin[k][0] * d[0] + lin[k][1] * d[1] + lin[k][2] * d[2] for k in range(3))
                                          for d in q)
                            t.dmg = tuple((d[0], d[1], -d[2]) for d in (q[0], q[2], q[1]))
                    if keep is not None and not keep(tri):
                        continue
                    tris.append(t)
                if fast is not None and tris is not fast:
                    nat.check("load triangles", [_tri_fields(t) for t in fast], [_tri_fields(t) for t in tris])
                if keep is not None:
                    self.report[f"showroom patch {base}"] += (f"{'; ' if self.report[f'showroom patch {base}'] else ''}"
                                                             f"{m['name']} {mat.name} {'S' if md is not file_md else '0'}: "
                                                             f"{len(tris)} of {m['tris']} kept")
                if wires:
                    # the heater's wires as geometry at LOD0, as FM4's own (its lower levels stay out: fm4_material)
                    if tex is None:
                        tex = TexCache(self.lib, self.zip)
                    wm = Mat(mat.name, mat.base, mat.shader, mat.family, mat.colour, mat.eff)
                    wm.wires = True
                    bands = defrost_bands(tex, mat)
                    tris = defrost_wires(tris, bands, wm, self.defrost_drop_ends)
                    self.report["defroster wires"] = (
                        f"{base} {m['name']}: {len(tris)} triangles, {len(bands)} wire(s) a repeat of its picture, "
                        + ", ".join(f"v {b0:.3f}..{b1:.3f}" for b0, b1 in bands))
                if needle:
                    # a needle is modelled about its bone (fm2023-car-formats.md, "Bones"): the bone's origin is the
                    # pivot, its rows the local axes in the car's space (row-vector matrices); FM4 space as the
                    # points (x kept, z negated)
                    w = bone["world"]
                    nd = self.needles.setdefault(bone["name"], {
                        "tris": [], "pivot": (w[3][0], w[3][1] + self.dy, -w[3][2] + self.dz),
                        "axes": [(w[k][0], w[k][1], -w[k][2]) for k in range(3)]})
                    nd["tris"].extend(tris)
                    continue
                if not kit and bone is not None and bone["name"] in self.bone_parts:
                    self.mesh_part[(base, len(meshes))] = self.bone_parts[bone["name"]]
                meshes.append((m["name"], frozenset(lv), tris))
            # normals: per file, each mesh smoothed with the meshes of its lowest level (SOURCE_FIRST: the triangles with
            # FM2023's own normals keep them; their faces still count for their neighbours')
            for lvl in "012345":
                group = [t for _, lv, ts in meshes if lvl in lv for t in ts]
                own = [t for _, lv, ts in meshes if min(lv) == lvl for t in ts if t.n is None]
                if own:
                    smooth_normals_subset(group, own, self.angle_normals)
            (self.kits if kit else self.files)[base] = (part, interior, meshes)
            if not kit:
                self.file_rel[base] = rel
        if tex is not None:
            tex.close()
        if clear_decals:
            self.report["outside decals left out (LOD1-5)"] = ", ".join(clear_decals)
        if details:
            self.report["outside details as decals"] = ", ".join(f"{k} {v}" for k, v in sorted(details.items()))
        if self.source_normals:
            nc = self.normal_counts
            self.report["normals (source)"] = (
                f"FM2023's own on {nc['meshes']} meshes, {nc['triangles']} triangles ({nc['triangles turned']} turned to "
                f"the winding written); recomputed on {nc['meshes recomputed']} meshes without them "
                f"({nc['triangles recomputed']} triangles), parts_from files, needles and generated geometry")
        missing = sorted(set(kit_bases) - set(self.kits))
        if missing:
            raise ConvError(f"registry kits name FM2023 part files the car does not have: {missing}")
        missing = sorted(self.needle_bones - set(self.needles))
        if missing:
            raise ConvError(f"registry gauges name bones no interior mesh turns on: {missing}")
        for nd in self.needles.values():
            smooth_normals_subset(nd["tris"], nd["tris"])
        if self.drop_pieces or self.add_meshes:
            self.piece_edits()
        self.edit_materials()
        self.add_cabin_labels()
        self.add_cabin_meshes()
        self.repainted_markings()
        self.metal_badges()
        self.sticker_shading()
        # a moving part (registry moving_parts) FM2023 draws at LOD0 only (a wing's struts, showroom meshes `0S`) would be
        # missing from the lower-LOD file, and FM4 moves a part only if that file has it (parts only in _lod0 /
        # _cockpit never followed their bones): its LOD0 meshes serve LOD1 too.  Parts with lower-LOD meshes of their own
        # are left as they are.  Registry moving_parts "lod1_copies": true (a car built before it, whose LOD0-only
        # pieces stay as they were, has none)
        lower = defaultdict(lambda: not self.moving_lod1)
        for (base, mi), part in self.mesh_part.items():
            if base in self.files and any(l in "12345" for l in self.files[base][2][mi][1]):
                lower[part] = True
        copied = Counter()
        for (base, mi), part in list(self.mesh_part.items()):
            if base in self.files and not lower[part] and part in set(self.bone_parts.values()):
                # a mesh entry of its own (build_models' pieces take one level group per mesh)
                meshes = self.files[base][2]
                name, lv, tris = meshes[mi]
                self.mesh_part[(base, len(meshes))] = part
                meshes.append((name, frozenset({"1"}), tris))
                copied[part] += len(tris)
        if copied:
            self.report["moving parts at LOD1"] = ", ".join(f"{p} {n} triangles (LOD0's: no lower-detail mesh)"
                                                            for p, n in sorted(copied.items()))
        self.report["FM2023 part files converted"] = len(self.files)
        if self.kits:
            self.report["FM2023 kit part files converted"] = ", ".join(self.kits)
        self.report["ambient occlusion"] = (f"{len(with_ao)} part files from their AO maps (UV set {AO_UVSET}); "
                                            f"without one: {', '.join(sorted(set(self.files) - with_ao))}")
        self.report["FM2023 part files left out"] = ", ".join(sorted(self.left_out))

    def load_entries(self):
        """(relative name, model data, None) of the car's own model files, then (relative name, model data, (entry, zip,
        translate)) of the registry "parts_from" files: [{"source": another FM2023 car's zip name, "files": {its part file
        base: [dx, dy, dz] (metres in its car space: where the part sits in this car)}, "replace": [this car's part file bases
        left out]}] - another car's own part in place of the source's (for example, the seats and door cards of a car with
        the same cabin, where the source has other ones)."""
        for rel, data in self.model_entries(("*.modelbin",)):
            yield rel, data, None
        for e in self.parts_from:
            z = Path(EXTRA_CAR_ZIPS[e["source"].lower()])
            if not z.is_file():
                raise ConvError(f"registry parts_from: no {z}")
            # a file's place: [dx, dy, dz], or {"matrix": [[a, b, c, tx], [d, e, f, ty], [g, h, i, tz]]} - an affine map
            # from the other car's space into this car's (a lamp fitted inside another lens by a script)
            want = {k.lower(): (tuple(tuple(float(c) for c in row) for row in v["matrix"]) if isinstance(v, dict)
                                else tuple(float(c) for c in v)) for k, v in e["files"].items()}
            # and with the matrix a "warp" {"sigma": m, "points": [[x, y, z, dx, dy, dz]]} after it (this car's space): each
            # point moved by the pairs' moves weighted exp(-d^2 / sigma^2), normalised (a lamp's frame onto another lens's
            # outline)
            self.warps.update({k.lower(): v["warp"] for k, v in e["files"].items() if isinstance(v, dict) and v.get("warp")})
            got = []
            for rel, data in modelbin.entries(str(z), ("*.modelbin",)):
                low = rel.lower()
                base = low.rsplit("/", 1)[-1][:-len(".modelbin")]
                if "__slod" in low or not low.startswith("scene/") or base not in want:
                    continue
                if base in self.files:
                    raise ConvError(f"registry parts_from: {base} is the source's own too; name it in replace")
                got.append(base)
                yield rel, data, (e, z, want[base])
            missing = sorted(set(want) - set(got))
            if missing:
                raise ConvError(f"registry parts_from: {e['source']} has no {missing}")
            self.report[f"parts from {e['source']}"] = (
                ", ".join(f"{b} (moved {want[b][0]:+.4f} {want[b][1]:+.4f} {want[b][2]:+.4f})"
                          if isinstance(want[b][0], float) else f"{b} (affine map)" for b in got) +
                "; in place of " + ", ".join(sorted(f.lower() for f in e.get("replace", ()))))

    def edited_material(self, mat, like, e):
        """A Mat for a material_edits entry: `like` (another material) or mat itself, named e["name"] if set, in e["rgb"] if
        set - its colour, and a decal's, stitch's or label's ink (LABEL_TINT, label_tint) - else as it is."""
        base = like or mat
        eff = dict(base.eff)
        colour = base.colour
        if e.get("rgb"):
            rgb = tuple(int(c) for c in e["rgb"][:3])
            lin = tuple(_lin(float(c)) for c in rgb)
            if decal_kind(base) or tile_kind(base) or badge_decal(base):
                eff[LABEL_TINT] = (1, lin + (1.0,))
                eff.pop(LABEL_USE_BASE, None)
                eff[modelbin.PARAM_COLOUR] = (1, lin + (1.0,))
            else:
                tex = eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
                mean = self.lib.mean(tex) if tex else None
                eff[modelbin.PARAM_COLOUR] = (1, tuple(lin[k] / max(1e-6, _lin(mean[k])) if mean else lin[k]
                                                       for k in range(3)) + (1.0,))
            colour = rgb
        if e.get("texture"):
            # "texture": one of the car's own pictures (registry own_textures) in place of the material's picture, its alpha
            # the coverage (the source's alpha mask dropped): a stitch's or label's repeat drawn by hand (a manual car's
            # seat seams, one row of stitches where FM2023's strip has two and a groove)
            eff[modelbin.PARAM_BASE_TEXTURE] = (6, e["texture"].lower())
            eff.pop(PARAM_ALPHA_TEXTURE, None)
        m = Mat(e.get("name") or base.name, base.base, base.shader, base.family, colour, eff)
        for a in ("off_paint", "outside", "wires", "clear"):
            setattr(m, a, getattr(base, a))
        return m

    def piece_edits(self):
        """Registry "drop_pieces" and "add_meshes" (only for a car that sets them; nothing changes otherwise).

        Both work in the source's own car space (FM2023's / FH5's axes, +z front, as material_edits' poly_zy), so a change
        of the car's placement (its wheel heights) leaves them where they are.

        "drop_pieces": [{"files": [part file bases], "box": [x0, y0, z0, x1, y1, z1] (the source's car space), "levels":
        "012345" (optional), "by": "piece" (default) or "triangle", "why"}] - every connected piece
        (triangles of one mesh joined by shared corners) lying wholly inside the box is left out, at every level it names: a
        fitting a variant of the car never had (bumper guards, headrests) whose panel is whole underneath; "triangle":
        every triangle whose centre is in the box (a letter of a script modelled in one piece).

        "add_meshes": [{"file": part file base, "npz": a file under DATA with "P" (n, 3, 3) triangles in the source's car
        space, wound as the source's own (the load's corner swap makes them FM4's) and optionally "UV" (n, 3, 2) FM2023-style UV0 (mirror
        glass, screens) - or "grid": a flat picture's quad laid over a part's surface, made here from the source's own
        faces (surface_grid: nothing game-derived kept on disk) -, "material": the name of a material that file already has
        (the new triangles take it), or
        "file:material" (another part file's: a label picture as an outside badge), "levels":
        "0" (default) or e.g. "012", "ao": "dropped" (optional: the AO of what drop_pieces took out there), "why"}] - prepared
        geometry added to a part file: a part of another shape (a round
        mirror head, a lens, a letter).  Each new corner takes the damage offset and (paint only) the livery layout of the
        file's nearest corner of the same level, so it dents and takes liveries with its panel; normals are smoothed over
        the new triangles alone."""
        import numpy as np
        # each file's materials before anything is taken out (a new part can take a material whose old pieces go)
        file_mats = {b: {t.src.name.lower(): t.src for _, _, ts in ms for t in ts} for b, (_, _, ms) in self.files.items()}
        dropped = []
        gone = defaultdict(list)         # part file base -> (levels, Tri) drop_pieces took out (add_meshes "ao")

        def src_space(p):
            # FM4 model space -> the source's car space (the load's placement undone)
            return (p[0], p[1] - self.dy, -(p[2] - self.dz))
        for spec in self.drop_pieces:
            x0, y0, z0, x1, y1, z1 = (float(v) for v in spec["box"])

            def in_box(p):
                q = src_space(p)
                return x0 <= q[0] <= x1 and y0 <= q[1] <= y1 and z0 <= q[2] <= z1
            want = set(spec.get("levels", "012345"))
            for base in (b.lower() for b in spec["files"]):
                if base not in self.files:
                    raise ConvError(f"registry drop_pieces: no part file {base}")
                part, interior, meshes = self.files[base]
                kept_meshes, n_out = [], 0
                for name, lv, tris in meshes:
                    if not (set(lv) & want):
                        kept_meshes.append((name, lv, tris))
                        continue
                    # pieces: triangles joined by a shared corner (positions rounded to 0.1 mm)
                    parent = list(range(len(tris)))

                    def root(i):
                        while parent[i] != i:
                            parent[i] = parent[parent[i]]
                            i = parent[i]
                        return i
                    first = {}
                    for i, t in enumerate(tris):
                        for p in t.p:
                            j = first.setdefault(_key(p), i)
                            a, b = root(i), root(j)
                            if a != b:
                                parent[a] = b
                    inside = defaultdict(lambda: True)
                    for i, t in enumerate(tris):
                        r = root(i)
                        if inside[r] and not all(in_box(p) for p in t.p):
                            inside[r] = False
                    if spec.get("by") == "triangle":
                        # "by": "triangle": every triangle whose centre lies in the box, whatever piece it is part of (a
                        # letter of a script modelled in one piece with its bar); "materials": [FM2023 material names] only
                        # those materials' triangles (the V12 hybrid's bumper backFacingGeo lying on its tail lamps'
                        # faces, which z-fought them: a lamp black at some angles)
                        mats_ = {m.lower() for m in spec.get("materials", ())}
                        keep = [t for t in tris if not (in_box(t.centroid()) and (not mats_ or t.src.name.lower() in mats_))]
                    else:
                        keep = [t for i, t in enumerate(tris) if not inside[root(i)]]
                    kept_ids = {id(t) for t in keep}
                    gone[base] += [(lv, t) for t in tris if id(t) not in kept_ids]
                    n_out += len(tris) - len(keep)
                    kept_meshes.append((name, lv, keep))
                self.files[base] = (part, interior, kept_meshes)
                dropped.append(f"{base} {n_out} triangles in {spec['box']}")
        if dropped:
            self.report["drop_pieces"] = "; ".join(dropped)
        added = []
        for k_spec, spec in enumerate(self.add_meshes):
            base = spec["file"].lower()
            if base not in self.files:
                raise ConvError(f"registry add_meshes: no part file {base}")
            part, interior, meshes = self.files[base]
            lv = frozenset(spec.get("levels", "0"))
            f_, _, n_ = spec["material"].lower().rpartition(":")
            if f_:
                # "material": "file:material" - another file's material (mats_seen): the V12 hybrid's nose badge, the
                # wings picture of its steering wheel's label (ast_badge_010) on a quad over the nose; an outside label
                # there (outside_label), baked into the outside sheet as the Emira's nose roundel
                src_ = self.mats_seen.get((f_, n_))
                if src_ is None:
                    raise ConvError(f"registry add_meshes: no material {n_} in {f_}")
                mat = Mat(src_.name, src_.base, src_.shader, src_.family, src_.colour, src_.eff)
                mat.outside = not interior and outside_label(mat)
            else:
                mat = file_mats.get(base, {}).get(n_)
            if mat is None:
                raise ConvError(f"registry add_meshes: {base} has no material {spec['material']}")
            if "grid" in spec:
                # made here from the source's own faces (surface_grid), the same arrays an "npz" of it holds
                if k_spec not in self.grid_tris:
                    raise ConvError(f"registry add_meshes grid: no part file {spec['grid']['file']} to sample")
                P, UV = surface_grid(self.grid_tris[k_spec], spec["grid"])
                stem, made = spec["grid"]["name"], (f"a grid over {spec['grid']['file']} "
                                                    f"({', '.join(spec['grid']['materials'])})")
            else:
                z = np.load(DATA / spec["npz"])
                P, UV = z["P"], (z["UV"] if "UV" in z.files else None)
                stem, made = Path(spec["npz"]).stem, spec["npz"]
            # the file's corners of the first level named, for the damage offset and the livery layout
            near = [(p, t, k) for _, l, ts in meshes if min(lv) in l for t in ts for k, p in enumerate(t.p)]
            pts = np.array([p for p, _, _ in near]) if near else None
            # "ao": "dropped" - each new corner takes the ambient occlusion of the nearest corner, of the same
            # material and level, among the triangles drop_pieces took out of this file (a letter put where a
            # letter was: a new digit in a removed one's place drew at AO 1.0 against the script's 0.57, brighter
            # than its neighbours), else of the file's own; unset, the new triangles have none (1.0), as before
            ao_pts = ao_src = None
            if spec.get("ao") == "dropped":
                ao_src = [(p, t.ao[k]) for l, t in gone.get(base, ()) if min(lv) in l and t.src is mat and t.ao
                          for k, p in enumerate(t.p)]
                if not ao_src:
                    ao_src = [(p, t.ao[k]) for _, l, ts in meshes if min(lv) in l for t in ts if t.src is mat and t.ao
                              for k, p in enumerate(t.p)]
                if not ao_src:
                    raise ConvError(f"registry add_meshes: {base} has no {spec['material']} corners with AO for \"ao\"")
                ao_pts = np.array([p for p, _ in ao_src])
            tris = []
            for i in range(len(P)):
                # placed as the load places the source's own triangles: (x, y + dy, -z + dz), corners 0, 2, 1
                q = [(float(x), float(y) + self.dy, -float(z) + self.dz) for x, y, z in P[i]]
                t = Tri((q[0], q[2], q[1]), mat)
                if t.fn is None:
                    continue
                if UV is not None:
                    t.uv0 = tuple(tuple(float(c) for c in UV[i, k]) for k in (0, 2, 1))
                if pts is not None:
                    js = [int(np.argmin(((pts - np.array(p)) ** 2).sum(1))) for p in t.p]
                    if any(near[j][1].dmg is not None for j in js):
                        t.dmg = tuple(near[j][1].dmg[near[j][2]] if near[j][1].dmg is not None else (0.0, 0.0, 0.0)
                                      for j in js)
                    if mat.family == "paint" and all(near[j][1].liv is not None for j in js):
                        t.liv = tuple(near[j][1].liv[near[j][2]] for j in js)
                if ao_pts is not None:
                    t.ao = tuple(float(ao_src[int(np.argmin(((ao_pts - np.array(p)) ** 2).sum(1)))][1]) for p in t.p)
                tris.append(t)
            smooth_normals_subset(tris, tris)
            meshes.append((f"added_{stem}", lv, tris))
            added.append(f"{base} {len(tris)} triangles ({spec['material']}, levels {''.join(sorted(lv))}) from {made}")
        if added:
            self.report["add_meshes"] = "; ".join(added)

    def edit_materials(self):
        """Registry "material_edits": [{"files": [part file bases], "materials": [FM2023 material names], "as": "file:material"
        (that file's material in their place: a file of this car, one parts_from replaces too, or "<car>/<file>" of a parts_from
        car), "rgb": [r, g, b] (sRGB, see edited_material), "name": the new material's name, "poly_zy": [[z, y], ...] and
        "x_range": [x0, x1] (only faces whose centre lies inside, the car space seen from the side and across), "texture": one of
        the car's own pictures (own_textures) as the material's picture (edited_material), "why"}] - another trim on the same
        faces (a port's dash and console in satin aluminium where the source has carbon, its door cards' insert and
        grab in Alcantara where a donor car's are leather).  Unset, nothing changes."""
        self.edit_fabric_tiles()
        for e in self.material_edits:
            if e.get("texture") and e["texture"].lower() not in self.virtual_textures:
                raise ConvError(f"registry material_edits: texture {e['texture']} is not one of own_textures")
            names = {n.lower() for n in e["materials"]}
            like = None
            if e.get("as"):
                f, _, n = e["as"].lower().rpartition(":")
                like = self.mats_seen.get((f, n))
                if like is None:
                    raise ConvError(f"registry material_edits: no material {n} in {f}")
            poly, xr = e.get("poly_zy"), e.get("x_range")
            made, done = {}, Counter()
            for base in (f.lower() for f in e["files"]):
                if base not in self.files:
                    raise ConvError(f"registry material_edits: no part file {base}")
                for _, _, tris in self.files[base][2]:
                    for t in tris:
                        if t.src.name.lower() not in names:
                            continue
                        if poly or xr:
                            c = t.centroid()
                            x, y, z = c[0], c[1] - self.dy, -(c[2] - self.dz)
                            if (xr and not xr[0] <= x <= xr[1]) or (poly and not _in_polygon(z, y, poly)):
                                continue
                        if id(t.src) not in made:
                            made[id(t.src)] = self.edited_material(t.src, like, e)
                        t.src = made[id(t.src)]
                        done[base] += 1
            if not done:
                raise ConvError(f"registry material_edits: nothing matched {sorted(names)} in {e['files']}")
            key = "material edits"
            self.report[key] = ((self.report[key] + "; ") if key in self.report else "") + (
                f"{', '.join(sorted(names))} -> {e.get('as') or 'its own'}{' ' + str(tuple(e['rgb'])) if e.get('rgb') else ''}"
                f" ({', '.join(f'{b} {n}' for b, n in done.items())} triangles)")

    def add_cabin_meshes(self):
        """Registry "cabin_meshes": [{"obj": a Wavefront OBJ under data\\ (FM2023 car space, metres; triangles or polygons,
        `usemtl` per group), "file": the part file base whose part and LOD0 they join, "materials": {OBJ material:
        "file:material" (its look)}, "rgb": {OBJ material: [r, g, b]} (optional, edited_material's), "why"}] - a few faces of
        our own in the cabin at LOD0: a manual car's open shelf where the source has its PCM screen and climate panel.  Normals
        smoothed within each material at 30 degrees.  Unset, nothing is added."""
        for e in self.cabin_meshes:
            base = e["file"].lower()
            if base not in self.files:
                raise ConvError(f"registry cabin_meshes: no part file {base}")
            verts, faces, cur = [], [], None
            for line in (DATA / e["obj"]).read_text().splitlines():
                tok = line.split()
                if not tok:
                    continue
                if tok[0] == "v":
                    verts.append(tuple(float(c) for c in tok[1:4]))
                elif tok[0] == "usemtl":
                    cur = tok[1]
                elif tok[0] == "f":
                    idx = [int(c.split("/")[0]) for c in tok[1:]]
                    idx = [i - 1 if i > 0 else len(verts) + i for i in idx]
                    faces += [(cur, (idx[0], idx[k], idx[k + 1])) for k in range(1, len(idx) - 1)]
            mats, counts = {}, Counter()
            for name, spec in e["materials"].items():
                f, _, n = spec.lower().rpartition(":")
                like = self.mats_seen.get((f, n))
                if like is None:
                    raise ConvError(f"registry cabin_meshes: no material {n} in {f}")
                mats[name] = self.edited_material(like, None, {"rgb": (e.get("rgb") or {}).get(name),
                                                               "name": f"{like.name}_{name}"})
            by_mat = defaultdict(list)
            for name, (a, b, c) in faces:
                if name not in mats:
                    raise ConvError(f"registry cabin_meshes: no material for {name} in {e['obj']}")
                p = [(x, y + self.dy, -z + self.dz) for x, y, z in (verts[a], verts[b], verts[c])]
                t = Tri((p[0], p[2], p[1]), mats[name])
                if t.fn is None:
                    continue
                by_mat[name].append(t)
                counts[name] += 1
            for name, tris in by_mat.items():
                smooth_normals_subset(tris, tris, self.angle_normals)
                self.files[base][2].append((f"cabin_mesh_{name}", frozenset({"0"}), tris))
            key = "cabin meshes"
            self.report[key] = ((self.report[key] + "; ") if key in self.report else "") + (
                f"{base} + {e['obj']}: " + ", ".join(f"{n} {v} as {e['materials'][n]}" for n, v in sorted(counts.items())))

    def edit_fabric_tiles(self):
        """Registry "fabric_tiles": [{"files": [part file bases], "materials": [FM2023 material names], "texture": one of the
        car's own pictures (own_textures, taken as it is) or a library texture (game path) whose brightness is the pattern,
        recoloured from "dark": [r, g, b] to "light": [r, g, b] (sRGB), "repeats_per_m": the picture's repeats per metre on
        the surface, "name": the new material's name, "mapping": "planar" (optional: laid flat per panel, planar_fabric), "why"}]
        - a woven pattern on a fabric as a repeating picture
        (bake_tiles, as perforated leather): a manual car's Pepita seat centres.  The surface's own UV0 carries it (FM2023
        lays its fabrics out flat there), its scale set so the picture repeats repeats_per_m times a metre on average over
        the faces.  Unset, nothing changes."""
        import numpy as np
        for e in self.fabric_tiles:
            game = e["texture"]
            dark, light = e.get("dark"), e.get("light")
            if game.lower() in self.virtual_textures:
                # one of the car's own pictures (own_textures), taken as it is
                path = game.lower()
                w, h, buf = self.virtual_textures[path]
                pic = np.frombuffer(bytes(buf), np.uint8).reshape(h * w, 4)
            else:
                key = game.lower().split("textures\\", 1)[-1].replace("\\", "/")
                info = self.lib.tinfo.get(key)
                if info is None:
                    raise ConvError(f"registry fabric_tiles: no library texture {game}")
                w, h, px = modelbin.swatch_rgba(self.lib.tz.read(info), 0)
                lum = np.frombuffer(bytes(px), np.uint8).reshape(h * w, 4)[:, :3].astype(np.float64).mean(axis=1)
                s = ((lum - lum.min()) / max(1e-6, lum.max() - lum.min()))[:, None]
                rgb = np.rint(np.array(dark, np.float64) + (np.array(light, np.float64) - np.array(dark, np.float64)) * s)
                pic = np.hstack([rgb, np.full((h * w, 1), 255.0)]).astype(np.uint8)
                buf = pic.tobytes()
                path = f"{e['name']}_repeat".lower()
                self.virtual_textures[path] = (w, h, buf)
            names = {n.lower() for n in e["materials"]}
            hits = [t for base in (f.lower() for f in e["files"]) if base in self.files
                    for _, lv, tris in self.files[base][2] if "0" in lv for t in tris
                    if t.src.name.lower() in names and t.uv0 is not None]
            if not hits:
                raise ConvError(f"registry fabric_tiles: nothing matched {sorted(names)} in {e['files']}")
            uv_area = sum(abs((t.uv0[1][0] - t.uv0[0][0]) * (t.uv0[2][1] - t.uv0[0][1]) -
                              (t.uv0[2][0] - t.uv0[0][0]) * (t.uv0[1][1] - t.uv0[0][1])) / 2 for t in hits)
            area = sum(t.area for t in hits)
            src0 = hits[0].src
            su0, sv0 = (src0.eff[hh][1] if src0.eff.get(hh, (None,))[0] == 2 else 1.0 for hh in PARAM_UV_SCALE)
            k = float(e["repeats_per_m"]) / math.sqrt(uv_area * su0 * sv0 / area)
            eff = dict(src0.eff)
            eff[modelbin.PARAM_BASE_TEXTURE] = (6, path)
            eff[PARAM_UV_SCALE[0]], eff[PARAM_UV_SCALE[1]] = (2, su0 * k), (2, sv0 * k)
            planar = ""
            if e.get("mapping") == "planar":
                # "mapping": "planar" - the pattern laid flat on each connected panel instead of FM2023's
                # UV0 (their UV0 stretches 2 x across the cushion, the rows bent and fanned). Per panel
                # (faces joined by shared corners, per part file) the plane across its area-weighted
                # normal, u along the car's x on that plane, v = u x n (no panel mirrored), in repeats
                # from the car's own origin (panels side by side line up in u), UV scale 1
                planar = self.planar_fabric(e, names, float(e["repeats_per_m"]))
                eff[PARAM_UV_SCALE[0]], eff[PARAM_UV_SCALE[1]] = (2, 1.0), (2, 1.0)
            for hh in (LABEL_TINT, LABEL_USE_BASE, LABEL_BASE_TINT):
                eff.pop(hh, None)
            eff[modelbin.PARAM_COLOUR] = (1, (1.0, 1.0, 1.0, 1.0))
            mean = tuple(int(round(v)) for v in pic[:, :3].mean(axis=0))
            mat = Mat(e["name"], src0.base, src0.shader, src0.family, mean, eff)
            mat.tile = True
            for t in hits:
                t.src = mat
            self.report["fabric tiles"] = ((self.report["fabric tiles"] + "; ") if "fabric tiles" in self.report else "") + (
                f"{', '.join(sorted(names))} -> {e['name']} ({len(hits)} triangles, {area:.3f} m2): {game.rsplit(chr(92), 1)[-1]}"
                f" {w} x {h}{f' in {tuple(dark)}..{tuple(light)}' if dark else ''}, {e['repeats_per_m']} repeats per metre "
                + (planar if planar else f"(UV scale {su0:g} x {sv0:g} -> {su0 * k:.3f} x {sv0 * k:.3f})"))

    def planar_fabric(self, e, names, repeats_per_m):
        """fabric_tiles "mapping": "planar" (edit_fabric_tiles): each matched LOD0 panel's UV0 replaced by its plane's
        coordinates in repeats; returns the report's text."""
        import numpy as np
        out = []
        for base in (f.lower() for f in e["files"]):
            if base not in self.files:
                continue
            tris = [t for _, lv, ts in self.files[base][2] if "0" in lv for t in ts
                    if t.src.name.lower() in names and t.uv0 is not None and t.fn is not None]
            if not tris:
                continue
            ids = {}
            corner = [[ids.setdefault(_key(p), len(ids)) for p in t.p] for t in tris]
            par = list(range(len(ids)))

            def find(a):
                while par[a] != a:
                    par[a] = par[par[a]]
                    a = par[a]
                return a
            for c in corner:
                for q in c[1:]:
                    a, b = find(c[0]), find(q)
                    if a != b:
                        par[b] = a
            panels = defaultdict(list)
            for t, c in zip(tris, corner):
                panels[find(c[0])].append(t)
            for ts in sorted(panels.values(), key=lambda ts: -len(ts)):
                n = np.sum([np.array(t.fn) * t.area for t in ts], axis=0)
                n /= np.linalg.norm(n)
                u = np.array([1.0, 0.0, 0.0]) - n[0] * n
                u /= np.linalg.norm(u)
                v = np.cross(u, n)
                for t in ts:
                    t.uv0 = tuple((float(np.dot(p, u) * repeats_per_m), float(np.dot(p, v) * repeats_per_m)) for p in t.p)
                out.append(f"{base} {len(ts)} (n {n[0]:+.2f} {n[1]:+.2f} {n[2]:+.2f})")
        return "(planar per panel: " + ", ".join(out) + ")"

    def add_cabin_labels(self):
        """Registry "cabin_labels": [{"file": part file base, "like": "file:material" (a badge material whose look the label
        takes), "mask": its alpha mask (a library texture's game path), "base": its picture (game path) or null (the mask's
        shape in rgb, embossed), "u": [u0, u1] (the share of the picture across, left to right), "centre": [x, y, z], "normal":
        [x, y, z] (the side it is read from), "up": [x, y, z] (FM2023 car space), "width": metres, "lift": metres off the
        surface, "rgb": [r, g, b], "name": its material's name}] - one label quad on LOD0, baked as the cockpit's other labels
        (bake_decals): a port's embroidered model name on a donor car's seats' headrests, which have none of their own."""
        for e in self.cabin_labels:
            base = e["file"].lower()
            if base not in self.files:
                raise ConvError(f"registry cabin_labels: no part file {base}")
            f, _, n = e["like"].lower().rpartition(":")
            like = self.mats_seen.get((f, n))
            if like is None:
                raise ConvError(f"registry cabin_labels: no material {n} in {f}")
            eff = dict(like.eff)
            eff[PARAM_ALPHA_TEXTURE] = (6, e["mask"])
            if e.get("base"):
                eff[modelbin.PARAM_BASE_TEXTURE] = (6, e["base"])
            else:
                eff.pop(modelbin.PARAM_BASE_TEXTURE, None)
            for h in (PARAM_NORMAL_TEXTURE, PARAM_RMAO_TEXTURE):
                eff.pop(h, None)
            mat = self.edited_material(Mat(e.get("name") or like.name, like.base, like.shader, like.family, like.colour, eff),
                                       None, {"rgb": e.get("rgb")})
            if e["mask"].lower() in self.virtual_textures:
                # one of the car's own pictures (registry own_textures)
                tw, th = self.virtual_textures[e["mask"].lower()][:2]
            else:
                key = e["mask"].lower().split("textures\\", 1)[-1].replace("\\", "/")
                info = self.lib.tinfo.get(key)
                if info is None:
                    raise ConvError(f"registry cabin_labels: no library texture {e['mask']}")
                tw, th = modelbin.swatch_info(self.lib.tz.read(info))[:2]
            u0, u1 = e.get("u", (0.0, 1.0))
            w = float(e["width"])
            h = w * th / ((u1 - u0) * tw)
            c = e["centre"]
            c4 = (c[0], c[1] + self.dy, -c[2] + self.dz)
            n4 = norm((e["normal"][0], e["normal"][1], -e["normal"][2]))
            up = (e["up"][0], e["up"][1], -e["up"][2])
            up4 = norm(vsub(up, tuple(n4[k] * dot(up, n4) for k in range(3))))
            r4 = cross(tuple(-v for v in n4), up4)
            lift = float(e.get("lift", 0.0015))

            def at(sr, su):
                return tuple(c4[k] + n4[k] * lift + r4[k] * sr * w / 2 + up4[k] * su * h / 2 for k in range(3))
            tl, tr, bl, br = at(-1, 1), at(1, 1), at(-1, -1), at(1, -1)
            tris = []
            for p, q in (((tl, bl, br), ((u0, 0.0), (u0, 1.0), (u1, 1.0))), ((tl, br, tr), ((u0, 0.0), (u1, 1.0), (u1, 0.0)))):
                t = Tri(p, mat)
                if t.fn is None or dot(t.fn, n4) <= 0:
                    raise ConvError(f"registry cabin_labels: the label on {base} does not face its normal")
                t.n = [n4] * 3
                t.uv0 = q
                tris.append(t)
            self.files[base][2].append(("cabin_label", frozenset({"0"}), tris))
            key = "cabin labels"
            self.report[key] = ((self.report[key] + "; ") if key in self.report else "") + (
                f"{base}: {e['mask'].rsplit(chr(92), 1)[-1]} u {u0:.3f}-{u1:.3f}, {w * 100:.1f} x {h * 100:.1f} cm at "
                f"{c[0]:+.4f} {c[1]:+.4f} {c[2]:+.4f}")

    def library_pictures(self):
        """Registry "library_textures": {name: {"from": a library picture (game path), "shape": a normal map (game path)
        whose alpha is the badge's outline and whose colour its relief (optional: without it the picture is taken as it is,
        a car's own livery picture with its alpha), "from_box" / "to_box": [u0, v0, u1, v1] (the
        design's box in the picture and where it goes in the shape's layout; default the whole sheet), "relief": 0..1 (how
        much the shape's normals shade the picture), "why"}} -> virtual_textures[name] (the picture moved into the shape's
        layout, shaded by its normals, alpha the outline) and [name + "_mask"] (the outline as a grey mask, for wheel_crest).
        For a badge whose own material has no coloured picture (a crest drawn as relief over a shared generic sheet at a
        near-black tint): the source game's coloured picture of the same design, read from the player's own files."""
        tex = TexCache(self.lib, self.zip)
        for name, e in self.library_cfg.items():
            got = tex.get(e["from"])
            if got is not None and not e.get("shape"):
                # no "shape": the picture as it is (a car's own livery picture), its alpha the mask
                w, h, px = got
                self.virtual_textures[name.lower()] = (w, h, bytes(px))
                self.virtual_textures[name.lower() + "_mask"] = (w, h, bytes(v for i in range(0, len(px), 4)
                                                                          for v in (px[i + 3],) * 4))
                continue
            shape = tex.get(e["shape"]) if e.get("shape") else None
            if got is None or shape is None:
                raise ConvError(f"registry library_textures {name}: no picture {e['from'] if got is None else e['shape']}")
            fw, fh, fpx = got
            w, h, spx = shape
            su0, sv0, su1, sv1 = e.get("from_box", (0.0, 0.0, 1.0, 1.0))
            du0, dv0, du1, dv1 = e.get("to_box", (0.0, 0.0, 1.0, 1.0))
            relief = float(e.get("relief", 0.0))
            # "normal_z": "rebuild" - a two-channel normal map (BC5: x and y only, blue 0) gets its z from x and y; read as
            # stored, z -1 turns the whole picture dark (a badge whose relief is only in such a map)
            rebuild_z = e.get("normal_z") == "rebuild"
            # "alpha": "from" - the outline from the picture's own alpha (a badge whose cut-outs are in its picture, the
            # normal map's alpha solid); default the shape's alpha
            alpha_from = e.get("alpha") == "from"
            lx, ly, lz = -0.3, 0.55, 0.78            # light from above, a little from the left, toward the viewer
            ln = math.sqrt(lx * lx + ly * ly + lz * lz)
            lx, ly, lz = lx / ln, ly / ln, lz / ln
            out, mask = bytearray(w * h * 4), bytearray(w * h * 4)
            for y in range(h):
                v = (y + 0.5) / h
                vs = sv0 + (v - dv0) / (dv1 - dv0) * (sv1 - sv0)
                fy = min(fh - 1, max(0, int(vs * fh)))
                for x in range(w):
                    o = (y * w + x) * 4
                    u = (x + 0.5) / w
                    us = su0 + (u - du0) / (du1 - du0) * (su1 - su0)
                    fx = min(fw - 1, max(0, int(us * fw)))
                    fo = (fy * fw + fx) * 4
                    a = fpx[fo + 3] if alpha_from else spx[o + 3]
                    mask[o:o + 4] = bytes((a, a, a, a))
                    # the normal map green up (TXCH 5 BC5 / RGBA with z in blue): shade = 1 - relief + relief x lambert
                    nx, ny, nz = (spx[o] / 127.5 - 1.0), (spx[o + 1] / 127.5 - 1.0), (spx[o + 2] / 127.5 - 1.0)
                    if rebuild_z:
                        nz = math.sqrt(max(0.0, 1.0 - nx * nx - ny * ny))
                    nl = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
                    lam = max(0.0, (nx * lx + ny * ly + nz * lz) / nl)
                    s = 1.0 - relief + relief * lam / lz
                    out[o:o + 4] = bytes((min(255, round(fpx[fo] * s)), min(255, round(fpx[fo + 1] * s)),
                                          min(255, round(fpx[fo + 2] * s)), a))
            self.virtual_textures[name.lower()] = (w, h, bytes(out))
            self.virtual_textures[name.lower() + "_mask"] = (w, h, bytes(mask))
        self.report["library pictures"] = ", ".join(
            f"{n} ({self.virtual_textures[n.lower()][0]} x {self.virtual_textures[n.lower()][1]} from "
            f"{e['from'].rsplit(chr(92), 1)[-1]})" for n, e in self.library_cfg.items())

    def repainted_markings(self):
        """Registry repainted_markings: a sticker's own picture in one colour with its shape thickened, its mesh and UVs kept.
        The 2021 AMG ONE's grille AMG is FM2023's sticker of the grille's wires, lines one texel of 2048 wide in the shape of the
        letters, faint in FM2023.  As it
        was, `badge`'s mirror coat showed it glossy and the sheet's reduction and mips thinned it away ("disappears at weird
        angles"); a solid logo in its place, as geometry or as a decal, was far too apparent.  uv: the part of the picture
        repainted; dilate: texels the lines grow by each way, as the sheet keeps one in four across.  bake_decals reads the new
        picture from virtual_textures."""
        if not self.repaint_cfg:
            return
        tex = TexCache(self.lib, self.zip)
        for base, cfg in self.repaint_cfg.items():
            if base not in self.files:
                raise ConvError(f"registry repainted_markings: no part file {base}")
            part, interior, meshes = self.files[base]
            stickers = [ts for _, _, ts in meshes if ts and livery_sticker(ts[0].src)]
            if not stickers:
                raise ConvError(f"registry repainted_markings: no sticker in {base}")
            tw, th, px = tex.get(stickers[0][0].src.eff[PARAM_STICKER_TEXTURE][1])
            u0, u1, v0, v1 = cfg["uv"]
            x0, x1 = int(u0 * tw), min(tw, math.ceil(u1 * tw))
            y0, y1 = int(v0 * th), min(th, math.ceil(v1 * th))
            w, h = x1 - x0, y1 - y0
            alpha = [px[(y * tw + x) * 4 + 3] for y in range(y0, y1) for x in range(x0, x1)]
            r = cfg.get("dilate", 0)
            # the largest alpha within r texels: along the rows, then the columns
            rows = [max(alpha[j * w + max(0, i - r):j * w + min(w, i + r + 1)]) for j in range(h) for i in range(w)]
            grown = [max(rows[jj * w + i] for jj in range(max(0, j - r), min(h, j + r + 1))) for j in range(h) for i in range(w)]
            buf = bytearray(bytes(tuple(cfg["rgb"]) + (0,)) * (tw * th))
            for j in range(h):
                for i in range(w):
                    buf[((y0 + j) * tw + x0 + i) * 4 + 3] = grown[j * w + i]
            path = f"{base}_repainted"
            self.virtual_textures[path] = (tw, th, bytes(buf))
            for ts in stickers:
                m = ts[0].src
                eff = dict(m.eff)
                eff[PARAM_STICKER_TEXTURE] = (6, path)
                clone = Mat(m.name, m.base, m.shader, m.family, m.colour, eff)
                for t in ts:
                    t.src = clone
                    t.ao = None          # paint in a grille's deep shade (AO 0.4-0.6) drew near black, shine off
            self.report["repainted markings"] = f"{base}: its own picture in {cfg['rgb']}, lines + {r} texels"
        tex.close()

    def metal_badges(self):
        """Registry metal_badges: a badge picture whose metal parts (its rmao map's green) are drawn in rgb, at every level.  The
        2021 AMG ONE's rear roundel at the foot of the fin (trunkBadge_a, mer_badge_014: Mercedes-Benz, star and
        wreath) is a mirror-metal disc round a rough star and lettering, the whole tinted 0.007 (linear); FM4's
        paint shader has no metal, so the tint drew it black, unseen on the black strip under it. Where the green
        is, rgb; elsewhere the picture x the tint, as before; the new picture from virtual_textures, the tint then
        1. Its lower levels are baked too (Mat.outside): flat they were the black mean. A flat base (flat_texture_*:
        the hypercar's steering-wheel roundel, its speedmark only in the normal map and rmao, a near-black tint) is
        its flat colour at the rmao's size. A badge in the cockpit stays a cockpit label (the interior sheet,
        bake_decals): only an outside one is cut out on the outside sheet (Mat.outside / off_paint). The texel loop
        in C when the library is there (newer_native.metal_badge), _metal_badge_py the reference."""
        if not self.metal_badge_cfg:
            return
        tex = TexCache(self.lib, self.zip)
        for base, cfg in self.metal_badge_cfg.items():
            if base not in self.files:
                raise ConvError(f"registry metal_badges: no part file {base}")
            part, interior, meshes = self.files[base]
            done = {}
            for _, _, ts in meshes:
                if not ts or not badge_decal(ts[0].src):
                    continue
                m = ts[0].src
                bp = m.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
                rp = m.eff.get(PARAM_RMAO_TEXTURE, (None, None))[1]
                if bp not in done:
                    got, rm = tex.get(bp), tex.get(rp)
                    if got is None and rm is not None and tex.flat(bp) is not None:
                        got = (rm[0], rm[1], bytes(int(round(v)) for v in tex.flat(bp)) * (rm[0] * rm[1]))
                    if got is None or rm is None:
                        raise ConvError(f"registry metal_badges: {base} {m.name} has no base or rmao picture")
                    tw, th, px = got
                    rw, rh, rpx = rm
                    tint = label_tint(m.eff)
                    lut = [_srgb(tint[k] * _lin(v)) for k in range(3) for v in range(256)]
                    nat = _newer_native()
                    buf = nat.metal_badge(px, tw, th, rpx, rw, rh, lut, cfg["rgb"]) if nat else None
                    if buf is None or nat.CHECK:
                        ref = _metal_badge_py(px, tw, th, rpx, rw, rh, lut, cfg["rgb"])
                        if buf is not None:
                            nat.check("metal_badge", bytes(buf), bytes(ref))
                        buf = ref
                    path = f"{base}_{m.name}_metal".lower()
                    self.virtual_textures[path] = (tw, th, bytes(buf))
                    done[bp] = path
                eff = {h: v for h, v in m.eff.items() if h not in (LABEL_TINT, LABEL_BASE_TINT, LABEL_USE_BASE)}
                eff[modelbin.PARAM_COLOUR] = (1, (1.0, 1.0, 1.0, 1.0))
                eff[modelbin.PARAM_BASE_TEXTURE] = (6, done[bp])
                clone = Mat(m.name, m.base, m.shader, m.family, m.colour, eff)
                if not interior:
                    clone.outside, clone.off_paint = True, True  # cut out (outside_detail): its lower levels are quads
                for t in ts:
                    t.src = clone
                    # the picture's own repeat: the roundel's v runs -0.98..0, past DECAL_UV_LIMIT, so it had stayed flat
                    fu = math.floor(sum(c[0] for c in t.uv0) / 3)
                    fv = math.floor(sum(c[1] for c in t.uv0) / 3)
                    t.uv0 = tuple((c[0] - fu, c[1] - fv) for c in t.uv0)
            self.report["metal badges"] = f"{base}: metal parts of its picture in {cfg['rgb']}, every level"
        tex.close()

    def sticker_shading(self):
        """Livery stickers (livery_sticker) by the surface under them, a mesh at a time (its corners' nearest
        LOD0 outside triangles of the same FM4 part). Over paint each corner takes that paint's normal and AO:
        a sticker is its own small mesh 0.5 mm over the panel, its normals from its own 40 triangles (the 2021
        AMG ONE's hood star: up to 3.6 degrees off the hood's, 0.8 on average; 0.1 at most with this), and on
        FM4's gloss paint shader its cut-away square broke the reflections with a visible edge. Over anything
        else (its "E PERFORMANCE" on the carbon sills, the AMG lettering on the lower grille) off_paint:
        bake_decals cuts it out on `badge`, as the paint shader would draw the car's paint round the picture.
        A flat badge plate on the paint (badge_decal, every corner within PAINT_BADGE_GAP of it: a door
        script, 8 triangles over a whole curved door) takes the paint's normals and AO the same way: with its
        own the door's AO, darker toward the sill, stopped at the plate's edge, a faint rectangle round the
        script. A raised emblem (the nose shield, its own relief) or a badge off the paint keeps its own."""
        under, stickers, plates, stripes = defaultdict(list), [], [], []
        for base, (part, interior, meshes) in self.files.items():
            if interior:
                continue
            for mi, (_, lv, ts) in enumerate(meshes):
                for t in ts:
                    if livery_sticker(t.src) or t.src.outside:
                        stickers.append(((base, mi), part, t))     # every level: bake_decals bakes them all
                    elif self.paint_badges and badge_decal(t.src):
                        plates.append(((base, mi), part, t))
                    elif STRIPE_LIVERY and t.src.family == "paint" and t.src.name.lower() in STRIPE_MATERIALS:
                        stripes.append((part, t))
                    elif "0" in lv and t.n is not None and t.fn is not None:
                        under[part].append((t, t.centroid()))

        def nearest(part, p):
            best = None
            for g, c in under.get(part, ()):
                if abs(c[0] - p[0]) > 0.5 or abs(c[1] - p[1]) > 0.5 or abs(c[2] - p[2]) > 0.5:
                    continue
                q, w = closest_on_tri(p, g.p)
                d = dot(vsub(q, p), vsub(q, p))
                if best is None or d < best[0]:
                    best = (d, g, w)
            return best
        # the same search in C (newer_native.nearest_tris), a triangle's corners at a time over the part's packed list
        nat = _newer_native()
        packed = {}

        def nearest_all(part, pts):
            if nat:
                if part not in packed:
                    from array import array
                    cands = under.get(part, ())
                    packed[part] = (array("d", [v for _, ce in cands for v in ce]),
                                    array("d", [v for g, _ in cands for corner in g.p for v in corner]))
                # each point's search is its own: long lists in chunks on the cores, the same answers
                step = -(-len(pts) // nat.workers())
                if len(pts) >= 256 and nat.workers() > 1:
                    parts = list(nat.pool().map(lambda i: nat.nearest_tris(packed[part][0], packed[part][1],
                                                                           pts[i:i + step]),
                                                range(0, len(pts), step)))
                    got = None if any(g is None for g in parts) else [h for g in parts for h in g]
                else:
                    got = nat.nearest_tris(packed[part][0], packed[part][1], pts)
                if got is not None:
                    out = [None if i < 0 else (d, under[part][i][0], w) for i, d, w in got]
                    if nat.CHECK:
                        key = [None if h is None else (h[0], id(h[1]), h[2]) for h in out]
                        want = [nearest(part, p) for p in pts]
                        nat.check("nearest_tris", key, [None if h is None else (h[0], id(h[1]), h[2]) for h in want])
                    return out
            return [nearest(part, p) for p in pts]
        # every sticker's and plate's corners searched up front, one list per part (the triangles searched, `under`, are
        # neither, and nothing below moves a corner): the same hits as a search per triangle
        hit_of = {}
        for group in (stickers, plates):
            by_part = defaultdict(list)
            for _, part, t in group:
                by_part[part].append(t)
            for part, ts in by_part.items():
                got = nearest_all(part, [p for t in ts for p in t.p])
                for i, t in enumerate(ts):
                    hit_of[id(t)] = got[3 * i:3 * i + 3]
        by_mesh = defaultdict(list)
        for mesh, part, t in stickers:
            by_mesh[mesh].append((part, t))
        on_paint, off = Counter(), Counter()
        for mesh, items in by_mesh.items():
            hits = [(t, hit_of[id(t)]) for part, t in items]
            corners = [h for _, hs in hits for h in hs]
            if not STRIPE_STICKERS_CUT and all(h is not None and h[1].src.family == "paint" and h[0] <= 0.02 ** 2
                                               for h in corners):
                for t, hs in hits:
                    t.n = [norm(tuple(sum(w[k] * g.n[k][i] for k in range(3)) for i in range(3))) or g.fn
                           for _, g, w in hs]
                    t.ao = tuple(sum(w[k] * (g.ao[k] if g.ao else 1.0) for k in range(3)) for _, g, w in hs)
                    on_paint[t.src.name] += 1
            else:
                m = items[0][1].src
                clone = Mat(m.name, m.base, m.shader, m.family, m.colour, m.eff)
                clone.off_paint, clone.outside = True, m.outside
                for _, t in items:
                    t.src = clone
                off[m.name] += len(items)
        if on_paint or off:
            self.report["livery stickers"] = (
                "over paint (its normals and AO): " + (", ".join(f"{k} {v}" for k, v in sorted(on_paint.items())) or "none")
                + "; cut out over carbon or grille: " + (", ".join(f"{k} {v}" for k, v in sorted(off.items())) or "none"))
        by_plate = defaultdict(list)
        for mesh, part, t in plates:
            by_plate[mesh].append((part, t))
        flat, kept = [], []
        for mesh, items in by_plate.items():
            hits = [(t, hit_of[id(t)]) for part, t in items]
            corners = [h for _, hs in hits for h in hs]
            gap = max(math.sqrt(h[0]) if h is not None else math.inf for h in corners)
            name = f"{mesh[0]} {items[0][1].src.name} {len(items)} ({gap * 1000:.1f} mm)"
            if all(h is not None and h[1].src.family == "paint" for h in corners) and gap <= PAINT_BADGE_GAP:
                for t, hs in hits:
                    t.n = [norm(tuple(sum(w[k] * g.n[k][i] for k in range(3)) for i in range(3))) or g.fn
                           for _, g, w in hs]
                    t.ao = tuple(sum(w[k] * (g.ao[k] if g.ao else 1.0) for k in range(3)) for _, g, w in hs)
                flat.append(name)
            elif self.off_paint_badges and not all(h is not None and h[1].src.family == "paint" for h in corners):
                m = items[0][1].src
                clone = Mat(m.name, m.base, m.shader, m.family, m.colour, m.eff)
                # outside too: baked at every level and cut to its picture (clip_to_picture; the W16 lettering's quad
                # reaches v -0.035..1.077, which bake_decals otherwise took for a repeating texture and left flat)
                clone.off_paint, clone.outside = True, True
                for _, t in items:
                    t.src = clone
                kept.append(name + " cut out")
            else:
                kept.append(name)
        if by_plate:
            self.report["badge plates"] = ("flat on the paint (its normals and AO): " + ", ".join(sorted(flat)) +
                                           "; their own: " + (", ".join(sorted(kept)) or "none"))
        # STRIPE_LIVERY: the factory stripes (stripe_schemes' materials, their own meshes a little over the panels, one per
        # panel) take the paint's normals and AO under each corner, as the stickers above.  With their own, each piece shaded
        # apart from the panel and from the next piece: a brightness step across the stripe at the hood / nose seam (the
        # striped mid-engine port).  A corner with no paint within 2 cm
        # keeps the stripe's own.
        if stripes:
            took, own, own_parts = 0, 0, Counter()
            by_part = defaultdict(list)
            for part, t in stripes:
                by_part[part].append(t)
            for part, ts in by_part.items():
                for t in ts:
                    hs = nearest_all(part, t.p)
                    ok = [h is not None and h[1].src.family == "paint" and h[0] <= 0.02 ** 2 for h in hs]
                    if not any(ok) or t.n is None:
                        own += 1
                        own_parts[part] += 1
                        continue
                    # corner by corner: a corner over an opening (the hood's S-duct) keeps its own
                    n0 = list(t.n)
                    a0 = list(t.ao) if t.ao else [1.0, 1.0, 1.0]
                    for c, (good, h) in enumerate(zip(ok, hs)):
                        if good:
                            _, g, w = h
                            n0[c] = norm(tuple(sum(w[k] * g.n[k][i] for k in range(3)) for i in range(3))) or g.fn
                            a0[c] = sum(w[k] * (g.ao[k] if g.ao else 1.0) for k in range(3))
                    t.n, t.ao = n0, tuple(a0)
                    took += 1
                    if not all(ok):
                        own_parts[part + " (some corners)"] += 1
            self.report["stripe shading"] = (f"the paint's normals and AO under them: {took} stripe triangles; their own "
                                             f"(no paint within 2 cm): {own}"
                                             + (f" ({', '.join(f'{k} {v}' for k, v in sorted(own_parts.items()))})"
                                                if own_parts else ""))


def closest_on_tri(p, tri):
    """(closest point of triangle tri to point p, its barycentric weights) (Ericson, Real-Time Collision Detection 5.1.5)."""
    a, b, c = tri
    ab, ac, ap = vsub(b, a), vsub(c, a), vsub(p, a)
    d1, d2 = dot(ab, ap), dot(ac, ap)
    if d1 <= 0 and d2 <= 0:
        return a, (1.0, 0.0, 0.0)
    bp = vsub(p, b)
    d3, d4 = dot(ab, bp), dot(ac, bp)
    if d3 >= 0 and d4 <= d3:
        return b, (0.0, 1.0, 0.0)
    vc = d1 * d4 - d3 * d2
    if vc <= 0 and d1 >= 0 and d3 <= 0:
        v = d1 / (d1 - d3)
        return tuple(a[i] + v * ab[i] for i in range(3)), (1 - v, v, 0.0)
    cp = vsub(p, c)
    d5, d6 = dot(ab, cp), dot(ac, cp)
    if d6 >= 0 and d5 <= d6:
        return c, (0.0, 0.0, 1.0)
    vb = d5 * d2 - d1 * d6
    if vb <= 0 and d2 >= 0 and d6 <= 0:
        w = d2 / (d2 - d6)
        return tuple(a[i] + w * ac[i] for i in range(3)), (1 - w, 0.0, w)
    va = d3 * d6 - d5 * d4
    if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
        w = (d4 - d3) / ((d4 - d3) + (d5 - d6))
        return tuple(b[i] + w * (c[i] - b[i]) for i in range(3)), (0.0, 1 - w, w)
    den = 1.0 / (va + vb + vc)
    v, w = vb * den, vc * den
    return tuple(a[i] + ab[i] * v + ac[i] * w for i in range(3)), (1 - v - w, v, w)


ARCH_CELL = 0.004              # arch_fit's side-view raster, metres
ARCH_FIT_FROM = 0.10           # arch_fit reads the arch from this far above the wheel centre: below it arches flare


def arch_fit(tris, x, cy, cz):
    """(dz, dy, radius, worst residual, edge points): the circle through a wheel's arch opening in side view,
    centre relative to (cz, cy). The outward-facing side skin (normal over 0.2
    toward the wheel's side, all of the triangle outboard of x - 6 cm, so the wheel
    well's liner stays out) is rasterised; at each height from ARCH_FIT_FROM to the
    arch's top the opening is scanned fore and aft from cz, and a circle fitted
    (least squares) through those edges and the top. Below ARCH_FIT_FROM arches
    flare (one car's rear edges run 10 cm wider at the centre's height than the
    circle). FM4's own cars sit within 1.0 cm of their arches' centres this way."""
    s = 1.0 if x >= 0 else -1.0
    half, below = 0.6, 0.15
    nz, ny = int(2 * half / ARCH_CELL), int((below + 0.6) / ARCH_CELL)
    z0, y0 = cz - half, cy - below
    grid = bytearray(nz * ny)
    for t in tris:
        if min(s * p[0] for p in t) <= s * x - 0.06:
            continue
        if not any(abs(p[2] - cz) < half + 0.05 and y0 - 0.01 < p[1] < y0 + ny * ARCH_CELL for p in t):
            continue
        e1, e2 = vsub(t[1], t[0]), vsub(t[2], t[0])
        n = cross(e1, e2)
        nl = math.sqrt(dot(n, n)) or 1.0
        if s * n[0] / nl <= 0.2:
            continue
        (ax, ay), (bx, by), (qx, qy) = [((p[2] - z0) / ARCH_CELL, (p[1] - y0) / ARCH_CELL) for p in t]
        den = (by - qy) * (ax - qx) + (qx - bx) * (ay - qy)
        if abs(den) < 1e-12:
            continue
        for gy in range(max(0, int(min(ay, by, qy))), min(ny - 1, int(max(ay, by, qy)) + 1)):
            for gx in range(max(0, int(min(ax, bx, qx))), min(nz - 1, int(max(ax, bx, qx)) + 1)):
                w0 = ((by - qy) * (gx - qx) + (qx - bx) * (gy - qy)) / den
                w1 = ((qy - ay) * (gx - qx) + (ax - qx) * (gy - qy)) / den
                if w0 >= -0.02 and w1 >= -0.02 and w0 + w1 <= 1.02:
                    grid[gy * nz + gx] = 1
    c = int(half / ARCH_CELL)
    g0 = int((below + ARCH_FIT_FROM) / ARCH_CELL)
    gtop = next((g for g in range(g0, ny) if grid[g * nz + c]), None)
    if grid[g0 * nz + c] or gtop is None:
        raise ConvError(f"centre_in_arches: no arch opening over the wheel at z {cz:+.3f}")
    pts = [(0.0, gtop * ARCH_CELL - below)]
    for g in range(g0, gtop, 5):
        a = c
        while a > 0 and not grid[g * nz + a]:
            a -= 1
        b = c
        while b < nz - 1 and not grid[g * nz + b]:
            b += 1
        if a > 0 and b < nz - 1:
            h = g * ARCH_CELL - below
            pts += [(a * ARCH_CELL - half, h), (b * ARCH_CELL - half, h)]
    # z^2 + y^2 + D z + E y + F = 0, least squares (normal equations, 3 x 3)
    S = [[0.0] * 4 for _ in range(3)]
    for z, y in pts:
        row = (z, y, 1.0)
        for i in range(3):
            for j in range(3):
                S[i][j] += row[i] * row[j]
            S[i][3] -= row[i] * (z * z + y * y)
    for i in range(3):
        pv = max(range(i, 3), key=lambda k: abs(S[k][i]))
        S[i], S[pv] = S[pv], S[i]
        for k in range(3):
            if k != i:
                f = S[k][i] / S[i][i]
                S[k] = [S[k][j] - f * S[i][j] for j in range(4)]
    d, e, f = (S[i][3] / S[i][i] for i in range(3))
    zc, yc = -d / 2, -e / 2
    rad = math.sqrt(zc * zc + yc * yc - f)
    res = max(abs(math.hypot(z - zc, y - yc) - rad) for z, y in pts)
    return zc, yc, rad, res, len(pts)


AO_UVSET = 2                   # FM2023's TEXCOORD set of the per-part AO maps (modelbin.py: Mesh "uv")
# FM2023's grille patterns tile over TEXCOORD set 1, a world-scale mapping of 2 units per metre on every grille mesh
# of the cars read (0.50 m per unit, U and V); times PARAM_UV_SCALE it gives the NSX's front-grille
# cells 8.3 x 3.3 cm a repeat (6 x 15, wide) and its side intakes' 2.5 cm (20 x 20).  Over set 0 (0.05 m per unit
# there) the cells came out a tenth of that size
GRILLE_UVSET = 1
AO_MIN = 0.15                  # the darkest a vertex's ambient term goes (fully occluded)
# on painted panels: the AO maps draw shut lines thin, and a dark vertex on one shades the whole of the
# large paint triangles beside it, a smudge (by the hood vents)
PAINT_AO = 0.35


def _load_tris_c(nat, md, m, mat, dy, dz, aomap, screen_set, detail, livery, morph, own_n):
    """Source.load's Tris of one of the car's own meshes (placed by (0, dy, dz) and the z flip) from newer_native's
    readers: the positions, area and face normal (mesh_tris), the AO (aomap: sample_ao over UV set AO_UVSET, paint's lift
    when mat is paint), uv0 (screen_set: that UV set; detail: moved into the picture's own repeat), liv (livery: UV set
    LIVERY_UVSET), dmg (morph: the damage morph), n (own_n: FM2023's own normals).  None: a reader declined (the Python
    loop then runs)."""
    ib, pb = md.index, md.buffers.get(-1)
    if ib is None or pb is None:
        return None
    w = md.bones[m["bone"]]["world"] if 0 <= m["bone"] < len(md.bones) else None
    got = nat.mesh_tris(ib.data, ib.stride, m["start"], m["count"], pb.data, m["scale"], m["offset"], w, dy, dz)
    if got is None:
        return None
    pts, af, ok = got
    ntri = len(ok)
    tc, ab = md.texcoords.get(m["layout"], {}), md.buffers.get(m["attr_buffer"])

    def uvs_of(uvset):
        if uvset not in tc or ab is None:
            return None
        return nat.mesh_uvs(ib.data, ib.stride, m["start"], m["count"], m["base"], ab.data, ab.stride, tc[uvset],
                            m["uv"][uvset])
    ao = uv0 = liv = dmg = None
    if aomap is not None:
        uv = uvs_of(AO_UVSET)
        ao = nat.sample_ao(uv, aomap, mat.family == "paint", AO_MIN, PAINT_AO) if uv is not None else None
        if ao is None:
            return None
        ao = ao.tolist()
    if screen_set is not None:
        uv0 = uvs_of(screen_set)
        if uv0 is None:
            return None
        uv0 = uv0.tolist()
    if livery:
        liv = uvs_of(LIVERY_UVSET)
        if liv is None:
            return None
        liv = liv.tolist()
    if morph:
        mb = md.morphs.get(m["morph_buffer"])
        got = (nat.mesh_morphs(ib.data, ib.stride, m["start"], m["count"], m["base"], mb.data, mb.stride, mb.count, w)
               if mb is not None else None)
        if got is None:
            return None
        dmg, nz = got[0].tolist(), got[1]
    # the tuples grouped by zip over one iterator (points of 3, corners of 3), then one Tri.made each
    def triples(values, k):
        it = iter(values)
        g = zip(*([it] * k))
        g3 = iter(g)
        return list(zip(g3, g3, g3))
    A = af.tolist()
    fns = list(zip(A[1::4], A[2::4], A[3::4]))
    if not all(ok):
        fns = [f if o else None for f, o in zip(fns, ok)]
    aos = list(zip(*([iter(ao)] * 3))) if ao is not None else [None] * ntri
    made = Tri.made
    out = [made(p, mat, a, ar, fn) for p, a, ar, fn in zip(triples(pts.tolist(), 3), aos, A[0::4], fns)]
    if own_n is not None:
        N = own_n[0]
        for t, n3 in zip(out, triples(N.tolist() if hasattr(N, "tolist") else N, 3)):
            t.n = list(n3)
    if uv0 is not None:
        if detail:
            for ti, t in enumerate(out):
                o6 = 6 * ti
                # as Source.load's loop: the sums in FM2023's corner order (0, 1, 2 = Tri's 0, 2, 1)
                fu = math.floor(sum((uv0[o6], uv0[o6 + 4], uv0[o6 + 2])) / 3)
                fv = math.floor(sum((uv0[o6 + 1], uv0[o6 + 5], uv0[o6 + 3])) / 3)
                t.uv0 = ((uv0[o6] - fu, uv0[o6 + 1] - fv), (uv0[o6 + 2] - fu, uv0[o6 + 3] - fv),
                         (uv0[o6 + 4] - fu, uv0[o6 + 5] - fv))
        else:
            for t, q in zip(out, triples(uv0, 2)):
                t.uv0 = q
    if liv is not None:
        for t, q in zip(out, triples(liv, 2)):
            t.liv = q
    if dmg is not None:
        for t, q, z in zip(out, triples(dmg, 3), nz):
            if z:
                t.dmg = q
    return out


def _tri_fields(t):
    """A Tri's values for FM4_NEWER_CHECK's comparison of Source.load's two paths."""
    return (t.p, t.ao, t.area, t.fn, t.n, t.uv0, t.liv, t.dmg)


def sample_ao(aomap, u, v):
    """Bilinear AO (0-1, 1 = open) at (u, v) of an AO map, clamped at the edges, lifted by AO_MIN."""
    w, h, g = aomap
    x, y = min(max(u * w - 0.5, 0.0), w - 1.0), min(max(v * h - 0.5, 0.0), h - 1.0)
    x0, y0 = int(x), int(y)
    x1, y1 = min(x0 + 1, w - 1), min(y0 + 1, h - 1)
    fx, fy = x - x0, y - y0
    top = g[y0 * w + x0] * (1 - fx) + g[y0 * w + x1] * fx
    bot = g[y1 * w + x0] * (1 - fx) + g[y1 * w + x1] * fx
    return AO_MIN + (1.0 - AO_MIN) * (top * (1 - fy) + bot * fy) / 255.0


def corner_angle(t, c):
    """The angle (radians) of triangle t at its corner c."""
    p = t.p[c]
    a, b = vsub(t.p[(c + 1) % 3], p), vsub(t.p[(c + 2) % 3], p)
    la, lb = math.sqrt(dot(a, a)), math.sqrt(dot(b, b))
    return math.acos(max(-1.0, min(1.0, dot(a, b) / (la * lb)))) if la > 0 and lb > 0 else 0.0


def smooth_normals_subset(group, own, angle=False, crease=CREASE_DEG):
    """Per-corner normals of the faces `own`: the area-weighted normals of the faces of `group` sharing the
    corner's position whose normals lie within CREASE_DEG of this face's.  angle (registry angle_normals): each face
    weighted by its corner angle there instead, which does not depend on which way a quad's diagonal runs: on a grid
    whose quads alternate their diagonals, area weights tilt neighbouring corners apart and a glossy panel's
    reflections zigzag with the grid (a rear bumper's shelf)."""
    lim = math.cos(math.radians(crease))
    at = defaultdict(list)
    for t in group:
        if t.fn is not None:
            for c, p in enumerate(t.p):
                at[_key(p)].append((t, corner_angle(t, c) if angle else t.area))
    for t in own:
        if t.fn is None:
            t.n = [(0.0, 1.0, 0.0)] * 3
            continue
        ns = []
        for p in t.p:
            sx = sy = sz = 0.0
            for g, w in at[_key(p)]:
                gf = g.fn
                if gf[0] * t.fn[0] + gf[1] * t.fn[1] + gf[2] * t.fn[2] >= lim:
                    sx += gf[0] * w
                    sy += gf[1] * w
                    sz += gf[2] * w
            ns.append(norm((sx, sy, sz)) or t.fn)
        t.n = ns


# ----------------------------------------------------------------------------------------------
# FM4 parts from indexed triangles

UV1_SCALE = model3car.UV1_SCALE
SH_C00, SH_L1 = model3car.SH_C00, model3car.SH_L1

# Damage.  FM4's car vertex shader (8D05A46C3584CA9E, capture
# 3000-race-chase-camera) fetches a damaged part's 4-byte per-vertex word (the part's second pool, stream 5) as
# FMT_10_11_11 signed - f0 bits 0-10 / 1023, f1 bits 11-21 / 1023, f2 bits 22-31 / 511 - and moves the vertex by
#     2 f1 (f0, sqrt(|1 - f0^2 - f2^2|), f2)  x  saturate(6 a)
# in model space, where a is the car's damage at the vertex: a trilinear sample of a 10 x 10 x 10 lattice over the
# car (vertex stream 1, two float4 per cell) that the game updates from collisions; c127.x = 0 turns it off.  So the
# word is the vertex's full-damage offset: a unit direction with y >= 0 and a signed half-length; 000003ff
# ((1, 0, 0), length 0) = no damage.  FM4's R8 / 458: offsets point into the car, 1-4 cm median, 4-10 cm at the
# 90th percentile (bumpers, lamps), up to 16-21 cm [V].  FM2023's MBuf is the same idea (modelbin.py) but
# shallower: on the 458 (fer_f142_10, both games) FM4's 90th percentile is 4.0 x FM2023's (median over 17
# parts; all vertices 4.5 x), so FM2023's offsets are scaled by DAMAGE_SCALE and capped at DAMAGE_MAX: FM4's
# deepest parts reach 10-11 cm at their 90th percentile (the 458's rear bumper, exhaust, bumper frame), and the
# NSX's door jambs - FM2023's deepest offsets, ~10 cm already, at the front of the door openings beside the
# cockpit eye (their copies in the cockpit file) - would otherwise reach 39 cm (a 15 cm cap left every one there).
# Per car the registry's "damage_scale" replaces it (build()): some cars' morph is deeper (x 4 gave one car's body a
# 3.5 cm median and the 10 cm cap at the 90th percentile, its rear lamps 9-10 cm, against its FM4 counterpart's
# 1.0 / 4.3 cm and 4.9-5.9 cm on the rear lamp glass, measured with a development tool): calibrate a car against
# FM4's closest own car's dents, as the 458 set x 4.
DAMAGE_SCALE = 4.0
DAMAGE_MAX = 0.10
NO_DAMAGE = model3car.NO_DAMAGE


def damage_word(d):
    """FM4's per-vertex damage word (big-endian, as the part's 4-byte pool holds it) for a full-damage offset d
    (FM2023's, FM4 axes, metres; None = none)."""
    if d is None:
        return NO_DAMAGE
    x, y, z = (v * DAMAGE_SCALE for v in d)
    m = math.sqrt(x * x + y * y + z * z)
    f1 = int(round(min(m, DAMAGE_MAX) / 2 * 1023))
    if f1 == 0:
        return NO_DAMAGE
    x, y, z = x / m, y / m, z / m
    if y < 0:                               # the shader rebuilds a y >= 0 direction: the sign goes into f1
        x, z, f1 = -x, -z, -f1
    f0 = max(-1023, min(1023, int(round(x * 1023))))
    f2 = max(-511, min(511, int(round(z * 511))))
    return struct.pack(">I", (f0 & 0x7FF) | ((f1 & 0x7FF) << 11) | ((f2 & 0x3FF) << 22))


FM4_DAMAGE_CAR = "AUD_R8V10_10"      # registry fm4_damage: FM4's standard damage response (5 / 35 / 98 mph, 249 of 314 cars)


def fm4_damage_table(ca, donor):
    """carattribs text with FM4 car `donor`'s three <DamageScalars>, <DamageScrape>, <PartDropGlobalScalar> and
    <CarDebris> in place of the template's (registry fm4_damage); the template's partDrop rows kept. Read from
    the player's FM4 files on every build."""
    other = model3car.donor_files(model3car.template_files(donor))["carattribs.xml"].decode("latin-1")
    nl = "\r\n" if "\r\n" in ca else "\n"
    rows = re.findall(r"<DamageScalars\b[^>]*/>", other)
    mine = list(re.finditer(r"<DamageScalars\b[^>]*/>", ca))
    if len(rows) != 3 or len(mine) != 3:
        raise ConvError(f"registry fm4_damage: {len(rows)} DamageScalars rows in {donor}, {len(mine)} in the car's "
                        f"carattribs (three each expected)")
    for m, row in reversed(list(zip(mine, rows))):
        ca = ca[:m.start()] + row + ca[m.end():]
    for pat in (r"<DamageScrape\b[^>]*/>", r"<PartDropGlobalScalar\b[^>]*/>", r"<CarDebris\s*/>|<CarDebris>.*?</CarDebris>"):
        theirs = re.search(pat, other, re.S)
        if theirs is None or not re.search(pat, ca, re.S):
            raise ConvError(f"registry fm4_damage: {pat[:22]} missing in {donor} or in the car's carattribs")
        block = re.sub(r"\r?\n", nl, theirs.group(0))
        ca = re.sub(pat, lambda _: block, ca, count=1, flags=re.S)
    return ca


def fm4_damage_dents(files, media, rep, known=None):
    """{name: bytes} of the car's model files with every body file's dent words made by dentsynth
    (registry fm4_damage): FM4's look, a word from each vertex's position, the same for a point in
    every part, LOD and the cockpit's copies; FM2023's own morph words replaced. Brake files untouched."""
    import car_native
    import dentsynth
    lod0 = next((n for n in files if n.lower() == f"{media.lower()}_lod0.carbin"), None)
    if lod0 is None:
        raise ConvError(f"registry fm4_damage: no {media.lower()}_lod0.carbin among the car's files")
    fr = dentsynth.frame(carbin.Carbin.parse(files[lod0]), car_native.dent_box)
    seed = dentsynth.seed_of(media)
    out = {}
    lines = []
    for n, d in files.items():
        if not n.lower().endswith(".carbin") or re.search(r"caliper|rotor", n.lower()):
            out[n] = d
            continue
        cb = carbin.Carbin.parse(d)
        added = dentsynth.add_pools(cb)
        made = dentsynth.apply(cb, fr, seed, car_native.dent_words)
        d = cb.to_bytes()
        for p in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4, known_materials=known):
            raise ConvError(f"{n}: the dent words fail the FM4 checks: {p}")
        lines.append(f"{n} {made:,} vertices" + (f" (words given to {', '.join(added)})" if added else ""))
        out[n] = d
    rep["dents"] = "; ".join(lines) + f"; seed {seed:08x} (registry fm4_damage, dentsynth)"
    return out


def decode_damage_word(w):
    """(dx, dy, dz) in metres of a damage word (int), as FM4's shader moves the vertex at full damage."""
    def sn(v, bits):
        v = v - (1 << bits) if v & (1 << (bits - 1)) else v
        return max(-1.0, v / ((1 << (bits - 1)) - 1))
    f0, f1, f2 = sn(w & 0x7FF, 11), sn((w >> 11) & 0x7FF, 11), sn((w >> 22) & 0x3FF, 10)
    y = math.sqrt(abs(1.0 - f0 * f0 - f2 * f2))
    return (2 * f1 * f0, 2 * f1 * y, 2 * f1 * f2)


def damage_stats(data):
    """{part: (vertices, moving, [|offset| of the moving ones])} of a built FM4 model file (LOD0 and LOD1-5
    pools), decoded as the game's shader reads the words."""
    out = {}
    nat = _newer_native()
    for p in carbin.Carbin.parse(data).model.parts:
        if not p.flag:
            continue
        mags = []
        n = 0
        for aux in (p.aux_lod0, p.aux_lod):
            if aux.stride != 4:
                continue
            n += aux.count
            # in C when the library is there (newer_native.damage_mags); the loop below the reference
            got = nat.damage_mags(aux.data, aux.count) if nat else None
            if got is not None and not nat.CHECK:
                mags.extend(got)
                continue
            ref = []
            for i in range(aux.count):
                d = decode_damage_word(struct.unpack_from(">I", aux.data, 4 * i)[0])
                m = math.sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])
                if m > 1e-4:
                    ref.append(m)
            if got is not None:
                nat.check("damage_mags", got, ref)
            mags.extend(ref)
        out[p.name] = (n, len(mags), mags)
    return out


_ONES3 = (1.0, 1.0, 1.0)
_ZERO_D = ((0.0, 0.0, 0.0),) * 3
_ZERO_UV = ((0.0, 0.0),) * 3


def _flat_tris(tris, damage):
    """One subsection's triangles as the flat arrays newer_native.pack_sub / part_bounds read (corner after corner): pos,
    nrm (Tri.p / Tri.n), ao (1.0 without Tri.ao), dmg_on / dmg (damage only: 1 a triangle with Tri.dmg, its offsets),
    uv0 (Tri.uv when the first triangle has one, as make_part tiles then), uv1_on / uv1 (Tri.uv1's); "floats": every
    position a float (sum() adds ints another way).  None where the C would not see what make_part's Python sees: a
    corner count other than 3, a UV pair of another type than the others it is compared with (a list never equals a tuple
    in the vertex key), a value that is no number."""
    from array import array
    from itertools import chain
    ch = chain.from_iterable
    try:
        ps = list(map(_tri_p, tris))
        ns = list(map(_tri_n, tris))
        if set(map(len, ps)) != {3} or set(map(len, ns)) != {3}:
            return None
        pts, nps = list(ch(ps)), list(ch(ns))
        if set(map(len, pts)) != {3} or set(map(len, nps)) != {3}:
            return None
        # (lists first, then the arrays: array() over a list is faster than over an iterator)
        n = len(tris)
        pl = list(ch(pts))
        out = {"pos": array("d", pl), "nrm": array("d", list(ch(nps))), "floats": set(map(type, pl)) == {float}}
        aos = list(map(_tri_ao, tris))
        if not any(aos):
            out["ao"] = array("d", _ONES3) * n
        else:
            if set(map(len, [a for a in aos if a])) != {3}:
                return None
            out["ao"] = array("d", list(ch([a or _ONES3 for a in aos])))
        out["dmg_on"] = out["dmg"] = None
        if damage:
            ds = list(map(_tri_dmg, tris))
            out["dmg_on"] = bytes(map(bool, ds))
            if not any(ds):
                out["dmg"] = array("d", bytes(72 * n))
            else:
                on = [d for d in ds if d]
                if set(map(len, on)) != {3} or set(map(len, ch(on))) != {3}:
                    return None
                out["dmg"] = array("d", list(ch(ch([d or _ZERO_D for d in ds]))))
        out["uv0"] = None
        if tris[0].uv is not None:
            us = list(map(_tri_uv, tris))
            if set(map(len, us)) != {3}:
                return None
            cs = list(ch(us))
            types = set(map(type, cs))
            if len(types) != 1 or not types <= {tuple, list} or set(map(len, cs)) != {2}:
                return None
            out["uv0"] = array("d", list(ch(cs)))
        u1 = list(map(_tri_uv1, tris))
        out["uv1_on"] = bytes(map(bool, u1))
        if not any(u1):
            out["uv1"] = array("d", bytes(48 * n))
        else:
            own = [u for u in u1 if u]
            if set(map(len, own)) != {3}:
                return None
            cs = list(ch(own))
            types = set(map(type, cs)) | ({tuple} if len(own) < len(u1) else set())
            if len(types) != 1 or not types <= {tuple, list} or set(map(len, cs)) != {2}:
                return None
            out["uv1"] = array("d", list(ch(ch([u or _ZERO_UV for u in u1]))))
    except (TypeError, ValueError):
        return None
    n = len(tris)
    if (len(out["pos"]) != 9 * n or len(out["nrm"]) != 9 * n or len(out["ao"]) != 3 * n or len(out["uv1"]) != 6 * n
            or (out["dmg"] is not None and len(out["dmg"]) != 9 * n)
            or (out["uv0"] is not None and len(out["uv0"]) != 6 * n)):
        return None
    return out


def _pack_sub_py(tris, tr_head, damage, off, hm, nv, restart):
    """make_part's loop over one subsection in Python (the reference of newer_native.pack_sub): (tr, vertex bytes, damage
    word bytes, indices with a restart between triangles, new vertices); the vertices numbered from nv.  tr_head: the
    swatch cell's tr[0..3] (not tiled), else None (UV0 from Tri.uv)."""
    nv0 = nv
    verts, words = bytearray(), bytearray()
    uv1s = [t.uv1[c] if t.uv1 else (UV1_SCALE * t.p[c][0], UV1_SCALE * t.p[c][2] + 1.0)
            for t in tris for c in range(3)]
    own_uv1 = any(t.uv1 for t in tris)
    if tr_head is None:
        uv0s = [uv for t in tris for uv in t.uv]
        tr = []
        for axis in (0, 1):
            tr += list(fm3conv.uv_transform([t[axis] for t in uv0s]))
    else:
        uv0s = None
        tr = list(tr_head)
    for axis in (0, 1):
        tr += list(fm3conv.uv_transform([t[axis] for t in uv1s] or [0.0]))
    index_of = {}
    idx = []
    k = 0
    for t in tris:
        for c in range(3):
            p, n = t.p[c], t.n[c]
            ao = t.ao[c] if t.ao else 1.0
            word = damage_word(t.dmg[c]) if damage and t.dmg else NO_DAMAGE
            key = (_key(p), round(n[0], 3), round(n[1], 3), round(n[2], 3), round(ao, 2),
                   uv0s[k] if uv0s else None, uv1s[k] if own_uv1 else None, word)
            vi = index_of.get(key)
            if vi is None:
                lx, ly, lz = p[0] - off[0], p[1] - off[1], p[2] - off[2]
                ln = math.sqrt(lx * lx + ly * ly + lz * lz)
                if ln > 0:
                    pos = (fm3conv.s16(lx / ln), fm3conv.s16(ly / ln), fm3conv.s16(lz / ln),
                           fm3conv.s16(min(1.0, ln / hm)))
                else:
                    pos = (0, 0, 0, 0)
                u1, v1 = uv1s[k]
                q = fm3conv.frame_quaternion(n, None)
                e0, e1 = ((fm3conv.enc_uv(uv0s[k][0], tr[0], tr[1]), fm3conv.enc_uv(uv0s[k][1], tr[2], tr[3]))
                          if uv0s else (0, 0))
                verts += struct.pack(">4h4H4h4h", *pos, e0, e1,
                                     fm3conv.enc_uv(u1, tr[4], tr[5]), fm3conv.enc_uv(v1, tr[6], tr[7]),
                                     *(fm3conv.s16(x) for x in q),
                                     # FM4's per-vertex ambient term (model3car.py's SH), scaled by the AO
                                     fm3conv.s16(SH_C00 * ao), fm3conv.s16(-SH_L1 * ao * n[1]),
                                     fm3conv.s16(SH_L1 * ao * n[2]), fm3conv.s16(-SH_L1 * ao * n[0]))
                words += word
                vi = nv
                index_of[key] = vi
                nv += 1
            idx.append(vi)
            k += 1
        idx.append(restart)
    return tr, bytes(verts), bytes(words), idx[:-1], nv - nv0


def make_part(name, subs_in, lod0_pool, report, atlas, index32=None, damage=None):
    """carbin.Part from [(lod, material, swatch RGBA, [Tri])]: vertices shared within a subsection (position,
    normal), each triangle a 3-index strip with a restart, UV0 on the swatch's atlas cell.  lod0_pool True:
    the LOD0 pool (_lod0 and _cockpit); False: the LOD1-5 pool (the lower-LOD file, 16-bit indices);
    "split": LOD0 subsections in the LOD0 pool, the others in the LOD1-5 pool (a wheel file).  index32:
    32-bit indices (default: as the LOD0 pool); damage: per-vertex damage pools (default by part name), each
    vertex's word from its Tri's FM2023 damage morph (damage_word; none: NO_DAMAGE)."""
    if damage is None:
        damage = bool(fm3conv.EXTERIOR_PARTS.match(name.lower()))
    # the loops in C when the library is there (newer_native.part_bounds / pack_sub over _flat_tris' arrays);
    # the Python below each call is the reference, FM4_NEWER_CHECK runs both
    nat = _newer_native()
    flat = {}                                          # id(tris) -> _flat_tris' arrays (None: the Python for that list)
    if nat:
        for _, _, _, tris in subs_in:
            if id(tris) not in flat:
                flat[id(tris)] = _flat_tris(tris, damage)
    bounds = None
    if nat and all(f is not None and f["floats"] for f in flat.values()):
        bounds = nat.part_bounds([flat[id(tris)]["pos"] for _, _, _, tris in subs_in])
    allp = None
    if bounds is None or nat.CHECK:
        allp = [p for _, _, _, tris in subs_in for t in tris for p in t.p]
        ref = ([min(p[k] for p in allp) for k in range(3)], [max(p[k] for p in allp) for k in range(3)],
               [sum(q[k] for q in allp) for k in range(3)])
        if bounds is not None:
            nat.check("part_bounds", bounds, ref)
        bounds = ref
    lo, hi, sums = bounds
    ncorners = sum(3 * len(tris) for _, _, _, tris in subs_in)
    off = [fm3conv.f32((lo[k] + hi[k]) / 2) for k in range(3)]
    half = [fm3conv.f32(max((hi[k] - lo[k]) / 2, 1e-4)) for k in range(3)]
    hm = math.sqrt(sum(h * h for h in half))
    big = bool(lod0_pool) if index32 is None else index32
    restart = 0x00FFFFFF if big else 0xFFFF
    pools = {0: [bytearray(), 0], 1: [bytearray(), 0]}
    words = {0: bytearray(), 1: bytearray()}          # the damage pools, one word per vertex
    subs = []
    shared = {}
    for lod, mat, sw, tris in subs_in:
        which = (0 if lod == 0 else 1) if lod0_pool == "split" else (0 if lod0_pool else 1)
        verts, nv = pools[which]
        if (which, id(tris)) in shared and shared[(which, id(tris))][0] == sw:
            _, tr, idx = shared[(which, id(tris))]
            subs.append(model3car.make_sub(mat, lod, tr, idx, big))
            continue
        tr_head = None
        if tris[0].uv is None:
            u0, v0 = atlas.uv(sw)
            tr_head = [fm3conv.f32(u0), 0.0, fm3conv.f32(v0), 0.0]
        got = None
        f = flat.get(id(tris))
        if f is not None and (f["uv0"] is not None) == (tr_head is None):
            got = nat.pack_sub(len(tris), f["pos"], f["nrm"], f["ao"], f["dmg_on"], f["dmg"], f["uv0"], f["uv1_on"],
                               f["uv1"], off + [hm, UV1_SCALE, DAMAGE_SCALE, DAMAGE_MAX, SH_C00, SH_L1, restart, nv],
                               tr_head)
        if got is None or nat.CHECK:
            ref = _pack_sub_py(tris, tr_head, damage, off, hm, nv, restart)
            if got is not None:
                nat.check("pack_sub", got, ref)
            got = ref
        tr, vb, wb, idx, n_new = got
        verts += vb
        words[which] += wb
        nv += n_new
        if nv >= (0xFFFFFF if big else 0xFFFF):
            raise ConvError(f"part {name}: {nv} vertices do not fit its index size")
        pools[which][1] = nv
        shared[(which, id(tris))] = (sw, tr, idx)
        subs.append(model3car.make_sub(mat, lod, tr, idx, big))
    p = carbin.Part()
    p.offset = None
    p.version = 5
    p.xform = struct.pack(">9f", *off, *(-h for h in half), *half)
    mean = [sums[k] / (len(allp) if allp is not None else ncorners) - off[k] for k in range(3)]
    p.raw28 = struct.pack(">f3f3I", 1.0, *mean, 0, 1, 1)
    p.n16, p.recs16, p.raw4, p.m2, p.recs2 = 0, b"", struct.pack(">I", 1), 0, b""
    transparent = any(m.lower() in carbin.TRANSPARENT_MATERIALS for _, m, _, _ in subs_in)
    p.raw12 = struct.pack(">3I", 0x01000000 if transparent else 0, 0, 0x01000000)
    p.name = name
    p.one, p.one2 = 1, 1
    p.subs = subs
    (d0, n0), (d1, n1) = pools[0], pools[1]
    p.pool_lod0 = model3car._pool(n0, 32, bytes(d0))
    p.pool_lod = model3car._pool(n1, 32, bytes(d1))
    p.flag = 1 if damage else 0
    p.aux_lod0 = model3car._pool(n0, 4, bytes(words[0])) if damage and n0 else model3car._pool(0, 0, b"")
    p.aux_lod = model3car._pool(n1, 4, bytes(words[1])) if damage and n1 else model3car._pool(0, 0, b"")
    report["FM4 vertices"] += n0 + n1
    report["FM4 triangles"] += sum(len(t) for _, _, _, t in subs_in)
    return p


class Pieces:
    """The car's triangles by FM4 part, material and swatch: one list per FM2023 mesh, with the LOD levels it
    serves (a mesh serving several levels keeps one list, so its FM4 vertices are shared between them)."""

    def __init__(self):
        self.lists = OrderedDict()           # (part, material, swatch, mesh id) -> [levels, [Tri]]

    def add(self, part, mat, sw, mesh, levels, tri):
        e = self.lists.get((part, mat, sw, mesh))
        if e is None:
            e = self.lists[(part, mat, sw, mesh)] = [set(levels), []]
        e[1].append(tri)

    def put(self, part, mat, sw, mesh, levels, tris):
        self.lists[(part, mat, sw, mesh)] = [set(levels), list(tris)]

    def subsections(self, lods):
        """{FM4 part: [(lod, material, swatch, tris)]} of the levels `lods` (one file's)."""
        out = defaultdict(list)
        for (part, mat, sw, _), (levels, tris) in self.lists.items():
            if not tris:
                continue
            for lod in sorted(levels & set(lods)):
                out[part].append((lod, mat, sw, tris))
        for part in out:
            out[part].sort(key=lambda s: (s[0], s[1], s[2]))
        return out

    def centre(self, part, lod=0):
        pts = [p for (pp, _, _, _), (levels, tris) in self.lists.items() if pp == part and lod in levels
               for t in tris for p in t.p]
        if not pts:
            return None
        return tuple((min(p[k] for p in pts) + max(p[k] for p in pts)) / 2 for k in range(3))


# ----------------------------------------------------------------------------------------------
# Build

DENSITY_REFERENCE = "AUD_R8V10_10"   # the tiling densities when the template has no such material (the NSX's
                                     # donor: an older template may have no grille1_alpha, bump_leather or carbon)
_reference_models = {}


def tiling_density(model, material, uvset=0, which=None):
    """Median UV repeats per metre (UV set 0 or 1) of a tiling material in an FM4 model (the donor's
    grille1_alpha: its UV0 is a tiling coordinate, -19..17 across the R8's bumpers; its cockpit bump_leather's
    UV1), from its triangles' edges.  None there: the same file of DENSITY_REFERENCE (which: "lod0" / "cockpit"),
    else 6.0."""
    got = _tiling_density(model, material, uvset)
    if got is None and which:
        if which not in _reference_models:
            dz = model3car.donor_files(model3car.template_files(DENSITY_REFERENCE))
            _reference_models[which] = carbin.Carbin.parse(dz[which])
        got = _tiling_density(_reference_models[which], material, uvset)
    return 6.0 if got is None else got


def _tiling_density(model, material, uvset=0):
    ratios = []
    k0 = 4 + 2 * uvset
    for p in model.model.parts:
        fl = p.floats()
        hm = math.sqrt(sum(x * x for x in fl[6:9]))
        for s in p.subs:
            if s.material.lower() != material or s.lod != 0:
                continue
            tr = struct.unpack(">8f", s.uvx)
            pool = p.pool_lod0

            def vert(i):
                q = struct.unpack_from(">4h4H", pool.data, i * 32)
                k = q[3] / 32767 * hm / 32767
                return ((fl[0] + q[0] * k, fl[1] + q[1] * k, fl[2] + q[2] * k),
                        (tr[2 * k0 - 8] + q[k0] / 65535 * tr[2 * k0 - 7],
                         tr[2 * k0 - 6] + q[k0 + 1] / 65535 * tr[2 * k0 - 5]))
            for a, b, c in strip_tris(s.ib.indices(), 0x00FFFFFF if s.ib.size == 4 else 0xFFFF)[:2000]:
                (pa, ua), (pb, ub) = vert(a), vert(b)
                d = math.dist(pa, pb)
                if d > 1e-3:
                    ratios.append(math.dist(ua, ub) / d)
    if not ratios:
        return None
    ratios.sort()
    return ratios[len(ratios) // 2]


class Lite:
    __slots__ = ("kind", "p")

    def __init__(self, p):
        self.kind, self.p = "opaque", p


def floor_tris(tris, report):
    """model3car.underside's floor (convex hull from above at the lowest point, facing down) as Tris.  Its plan points
    rounded and sorted in C when the library is there (newer_native.round_unique);
    model3car.underside_points the reference."""
    nat = _newer_native()
    points = None
    if nat and tris:
        from array import array
        from itertools import chain
        corners = list(chain.from_iterable(map(_tri_p, tris)))
        if set(map(len, corners)) == {3}:
            co = list(chain.from_iterable(corners))
            got = nat.round_unique(array("d", chain.from_iterable(zip(co[0::3], co[2::3]))))
            if got is not None:
                points = (got, min(co[1::3]) + 0.005)
    if points is None or nat.CHECK:
        ref = model3car.underside_points([Lite(t.p) for t in tris])
        if points is not None:
            nat.check("round_unique", points, ref)
        points = ref
    under = model3car.underside(None, report, points)
    out = []
    for f in under:
        t = Tri(tuple(tuple(p) for p in f.p), Mat("floor", family="under"))
        t.n = [(0.0, -1.0, 0.0)] * 3
        out.append(t)
    return out


FLOOR_WHEEL_MARGIN = 0.02      # metres kept clear round a tyre's footprint when the floor is cut (floor_clear_wheels)


def _clip_poly(poly, axis, value, keep_above):
    """The part of a convex polygon (lists of points) on one side of the plane p[axis] = value."""
    out = []
    for i, a in enumerate(poly):
        b = poly[(i + 1) % len(poly)]
        ina, inb = (a[axis] >= value) == keep_above, (b[axis] >= value) == keep_above
        if ina:
            out.append(a)
        if ina != inb:
            t = (value - a[axis]) / (b[axis] - a[axis])
            out.append(tuple(a[k] + (b[k] - a[k]) * t for k in range(3)))
    return out if len(out) >= 3 else []


def floor_wheel_boxes(src):
    """[(side, inner |x|, z0, z1)] model space: each tyre's footprint for floor_clear_wheels, from the tyre's inner face
    (the maker's track, registry track_m, less half the registry's tyre width) outward, its axle +- the tyre's radius,
    FLOOR_WHEEL_MARGIN round both."""
    dc = (src.entry.get("physics") or {}).get("Data_Car", {})
    track = src.entry.get("track_m")
    if "FrontTireWidthMM" not in dc:
        raise ConvError("floor_clear_wheels needs the registry's Data_Car tyre sizes")
    # without track_m the tyre's outer face is the data file's wheel transform (wheel_corners without a track: FM4's outer
    # track there), its inner face a tyre width in (a maker publishing no track; before, the build stopped)
    out = []
    for k, v in src.corners().items():
        if k not in ("LF", "RF", "LR", "RR") or "wheel" not in v:
            continue
        w = "Front" if k[1] == "F" else "Rear"
        width = dc[f"{w}TireWidthMM"] / 1000
        r = dc[f"{w}WheelDiameterIN"] * 0.0127 + width * dc[f"{w}TireAspect"] / 100
        zc = -v["wheel"][1][3][2] + src.dz
        side = 1.0 if v["wheel"][1][3][0] > 0 else -1.0
        if track:
            inner = track["front" if k[1] == "F" else "rear"] / 2 - width / 2 - FLOOR_WHEEL_MARGIN
        else:
            inner = abs(v["wheel"][1][3][0]) - width - FLOOR_WHEEL_MARGIN
        out.append((side, inner, zc - r - FLOOR_WHEEL_MARGIN, zc + r + FLOOR_WHEEL_MARGIN))
    return sorted(out)


FLOOR_FOOTPRINT_BAND = 0.10    # metres over the floor whose geometry outlines it (floor_footprint)
FLOOR_FOOTPRINT_STEP = 0.02    # metres: the outline's slices along z


def floor_footprint(floors, tris):
    """Each generated floor (floor_tris: the car's convex hull from above) replaced by the car's own outline at the
    floor: slices FLOOR_FOOTPRINT_STEP long, each from the leftmost to the rightmost point of
    the geometry within FLOOR_FOOTPRINT_BAND of the floor, runs of slices whose sides move
    under FLOOR_FOOTPRINT_STEP / 4 joined into one quad, at the floor's height. The hull
    bridges a waisted body: on the V12 hypercar (sills 6 cm inside the rear haunches and the
    front bumper) it stuck out past the sills as a black blade. Returns (floors, slices)."""
    ys = [p[1] for fl in floors for t in fl for p in t.p]
    if not ys:
        return floors, 0
    y = min(ys)
    top = y + FLOOR_FOOTPRINT_BAND
    bins = {}
    for t in tris:
        if t.fn is None or min(p[1] for p in t.p) > top:
            continue
        a, b, c = t.p
        n = min(40, max(1, int(max(math.dist(a, b), math.dist(b, c), math.dist(c, a)) / (FLOOR_FOOTPRINT_STEP / 2)) + 1))
        for i in range(n + 1):
            for j in range(n + 1 - i):
                u, v = i / n, j / n
                p = tuple(a[k] + (b[k] - a[k]) * u + (c[k] - a[k]) * v for k in range(3))
                if p[1] > top:
                    continue
                r = bins.setdefault(math.floor(p[2] / FLOOR_FOOTPRINT_STEP), [p[0], p[0]])
                r[0], r[1] = min(r[0], p[0]), max(r[1], p[0])
    # runs of consecutive slices with near-equal sides: one quad each (its sides the run's innermost)
    runs, cur = [], None
    for k in sorted(bins):
        lo, hi = bins[k]
        if (cur and k == cur[1] + 1 and abs(lo - cur[4]) < FLOOR_FOOTPRINT_STEP / 4
                and abs(hi - cur[5]) < FLOOR_FOOTPRINT_STEP / 4):
            cur[1] = k
            cur[2], cur[3] = max(cur[2], lo), min(cur[3], hi)
        else:
            cur = [k, k, lo, hi, lo, hi]
            runs.append(cur)
    src = floors[0][0].src if floors and floors[0] else Mat("floor", family="under")
    out = []
    for k0, k1, lo, hi, _, _ in runs:
        z0, z1 = k0 * FLOOR_FOOTPRINT_STEP, (k1 + 1) * FLOOR_FOOTPRINT_STEP
        q = [(lo, y, z0), (hi, y, z0), (hi, y, z1), (lo, y, z1)]
        for tri in ((q[0], q[1], q[2]), (q[0], q[2], q[3])):
            g = Tri(tri, src)
            if g.fn is not None and g.fn[1] > 0:
                g = Tri((tri[0], tri[2], tri[1]), src)
            g.n = [(0.0, -1.0, 0.0)] * 3
            if g.fn is not None:
                out.append(g)
    return [list(out) for _ in floors], len(bins)


def floor_clear_wheels(tris, boxes):
    """The generated floor with each wheel's footprint cut out: boxes [(x side +1 / -1, inner |x|, z0, z1)] in model
    space, each reaching outward from the tyre's inner face. The floor lies at the car's
    lowest point (a kit's lip, 11.6 cm over the ground), so drawn whole it sliced through
    the tyres. Each triangle is split along the box's planes; pieces inside it go."""
    out = []
    for t in tris:
        polys = [list(t.p)]
        for side, inner, z0, z1 in boxes:
            nxt = []
            for poly in polys:
                rest = poly
                for axis, value, above in ((0, side * inner, side < 0), (2, z0, False), (2, z1, True)):
                    outside = _clip_poly(rest, axis, value, above)
                    if outside:
                        nxt.append(outside)
                    rest = _clip_poly(rest, axis, value, not above)
                    if not rest:
                        break
            polys = nxt
        for poly in polys:
            for k in range(1, len(poly) - 1):
                q = Tri((poly[0], poly[k], poly[k + 1]), t.src)
                q.n = [(0.0, -1.0, 0.0)] * 3
                if q.fn is not None:
                    out.append(q)
    return out


def closest_on_triangle(p, a, b, c):
    """The point of triangle abc nearest to p (Ericson, Real-Time Collision Detection 5.1.5)."""
    ab, ac, ap = vsub(b, a), vsub(c, a), vsub(p, a)
    d1, d2 = dot(ab, ap), dot(ac, ap)
    if d1 <= 0 and d2 <= 0:
        return a
    bp = vsub(p, b)
    d3, d4 = dot(ab, bp), dot(ac, bp)
    if d3 >= 0 and d4 <= d3:
        return b
    vc = d1 * d4 - d3 * d2
    if vc <= 0 and d1 >= 0 and d3 <= 0:
        v = d1 / (d1 - d3)
        return tuple(a[k] + v * ab[k] for k in range(3))
    cp = vsub(p, c)
    d5, d6 = dot(ab, cp), dot(ac, cp)
    if d6 >= 0 and d5 <= d6:
        return c
    vb = d5 * d2 - d1 * d6
    if vb <= 0 and d2 >= 0 and d6 <= 0:
        w = d2 / (d2 - d6)
        return tuple(a[k] + w * ac[k] for k in range(3))
    va = d3 * d6 - d5 * d4
    if va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
        w = (d4 - d3) / ((d4 - d3) + (d5 - d6))
        return tuple(b[k] + w * (c[k] - b[k]) for k in range(3))
    den = 1.0 / (va + vb + vc)
    v, w = vb * den, vc * den
    return tuple(a[k] + ab[k] * v + ac[k] * w for k in range(3))


class SurfaceIndex:
    """Triangles in a 5 cm grid: is a point within tol of one facing the same way?"""
    CELL = 0.05

    def __init__(self, tris):
        self.grid = defaultdict(list)
        cell, fl = self.CELL, math.floor
        for t in tris:
            if t.fn is None:
                continue
            a, b, c = t.p
            for i in range(int(fl(min(a[0], b[0], c[0]) / cell)), int(fl(max(a[0], b[0], c[0]) / cell)) + 1):
                for j in range(int(fl(min(a[1], b[1], c[1]) / cell)), int(fl(max(a[1], b[1], c[1]) / cell)) + 1):
                    for k in range(int(fl(min(a[2], b[2], c[2]) / cell)), int(fl(max(a[2], b[2], c[2]) / cell)) + 1):
                        self.grid[(i, j, k)].append(t)

    def near(self, p, n, tol):
        cell = tuple(int(math.floor(p[k] / self.CELL)) for k in range(3))
        for t in self.grid.get(cell, ()):
            if dot(t.fn, n) > 0.9:
                q = closest_on_triangle(p, *t.p)
                if dot(vsub(p, q), vsub(p, q)) <= tol * tol:
                    return True
        return False


# Source part files of the families the converter takes as visual upgrades (registry "kits"): race pieces, wide bodies,
# second / third panel sets, roll cages; a numbered copy too (the NSX's towhookf_race_002)
KIT_FILE = re.compile(r"(_race|_wide|_b|_c)(_\d+)?$|^rollcage", re.I)
NONE_BLOCK = "none"                 # registry "kits": "none" / "upgrades": "none": left out on purpose, with kits_why / upgrades_why
# A reason that reads as work still to do, not a decision (a port's race kits went out "not offered yet"): no opt-out
PENDING_REASON = re.compile(r"\bnot (offered|done|added|built|converted|made) yet\b|\blater\b|\bfor now\b|\bto-?do\b|\btbd\b",
                            re.I)


def opted_blocks(c):
    """(kits dict, upgrades dict or None) of a registry entry; "none" (an opt-out, see missing_aftermarket) reads as
    no block."""
    kits, up = c.get("kits"), c.get("upgrades")
    return ({} if kits in (None, NONE_BLOCK) else kits), (None if up in (None, NONE_BLOCK) else up)


def kit_opt_outs(kits):
    """{source file base (lower case): reason} of the kit files a registry kits block leaves out on purpose: the files of
    a slot with "offer": false (its offer_why) and kits "left_out" ({file: reason})."""
    out = {}
    for k in kits.get("slots", []) + ([kits["roll_cage"]] if kits.get("roll_cage") else []):
        if not k.get("offer", True):
            files = [s.split("[")[0] for s in k.get("add", [])] + list((k.get("replace") or {}).values())
            for f in files:
                out[f.lower()] = str(k.get("offer_why") or "")
    for f, why in (kits.get("left_out") or {}).items():
        out[f.lower()] = str(why or "")
    return out


def missing_aftermarket(c, left_out, report):
    """Stop the build when a car would go out without its aftermarket parts by omission (a port
    shipped with stock parts only, its source's three race parts listed under "part files left
    out", and nobody had decided it; another port's race kits written down as "not offered yet"):
      - no "upgrades" block: FM4's performance tree is missing;
      - no "kits" block while the source has kit part files (KIT_FILE) left out;
      - a "kits" block that leaves kit part files out without saying why: each such file needs an opt-out, its slot's
        "offer": false + offer_why or an entry in kits "left_out" ({file: reason});
      - a reason that reads as work still to do (PENDING_REASON): a reason is a decision (the player's, or why FM4 cannot
        take the part: a duplicate of a stock piece, no slot for it).
    Leaving either block out on purpose: "kits": "none" + "kits_why" / "upgrades": "none" + "upgrades_why"."""
    probs = []
    for key in ("upgrades", "kits"):
        v = c.get(key)
        if v == NONE_BLOCK:
            why = str(c.get(f"{key}_why") or "").strip()
            if not why:
                probs.append(f'"{key}": "none" needs "{key}_why" (the reason it is left out)')
            elif PENDING_REASON.search(why):
                probs.append(f'"{key}_why" reads as work still to do ({PENDING_REASON.search(why).group(0)!r}): '
                             f'build the {key}, or give the decision')
            else:
                report[f"{key} left out (registry {key} none)"] = c[f"{key}_why"]
        elif v is not None and not isinstance(v, dict):
            probs.append(f'"{key}" is {v!r}: a block, or "none" with "{key}_why"')
    if "upgrades" not in c:
        probs.append('no "upgrades" block (FM4\'s performance tree: engine_template, body_template ...; '
                     'fm2023-playbook 2b), or "upgrades": "none" + "upgrades_why"')
    kit_files = sorted(b for b in left_out if KIT_FILE.search(b))
    if "kits" not in c and kit_files:
        probs.append(f'no "kits" block but the source has kit part files: {", ".join(kit_files)} (fm2023-playbook 2b), '
                     'or "kits": "none" + "kits_why"')
    if isinstance(c.get("kits"), dict) and kit_files:
        opted = kit_opt_outs(c["kits"])
        silent = [b for b in kit_files if not opted.get(b, "").strip()]
        if silent:
            probs.append(f'kit part files left out with no reason: {", ".join(silent)} (offer them in a kits slot, or a '
                         'slot\'s "offer": false + offer_why, or kits "left_out" {file: reason}; fm2023-playbook 2b)')
        pending = [b for b in kit_files if PENDING_REASON.search(opted.get(b, ""))]
        if pending:
            probs.append(f'kit part files left out with a reason that reads as work still to do: {", ".join(pending)}')
        told = [b for b in kit_files if b in opted]
        if told:
            report["kit files left out (registry offer false / kits left_out)"] = ", ".join(told)
    if probs:
        raise SystemExit(f"{c['media']}: " + "; ".join(probs))


def kits_from_table(c, zp, report):
    """Registry "kits_from_table": true (a new port's default; the ports before it keep their own kits blocks): the kits
    block decided from the source zip's own kit table (kitplan.py: carscene.py's reading of the car's .carbin), with the
    registry's own "kits" entries over it (kitplan.merge: its slots, roll_cage and left_out are opt-outs and fixes made
    by hand).  The build stops on anything FM4 cannot represent that the registry leaves undecided.  Returns
    (block, the decisions' text for kits_table.txt beside the report)."""
    import carscene
    import kitplan
    if c.get("kits") == NONE_BLOCK:
        raise SystemExit(f'{c["media"]}: registry kits_from_table with "kits": "none": one or the other')
    try:
        sc = carscene.from_zip(zp)
    except (carscene.SceneError, OSError, KeyError, ValueError) as e:
        raise SystemExit(f"{c['media']}: registry kits_from_table, but the car scene file does not read: {e}")
    shapes = kitplan.ZipShapes(zp, sc)
    p = kitplan.plan(sc, port_part_of(c), shapes.widths, COCKPIT_PARTS, shapes.same)
    kits, told = kitplan.merge(p["kits"], c.get("kits"))
    still = kitplan.resolved(p["unresolved"], kits)
    if still:
        raise SystemExit(f"{c['media']}: the kit table leaves these undecided (registry kits: a slot of their own, or "
                         "kits left_out {file: reason}): " + "; ".join(t for t, _ in still))
    report["kits from the source's kit table (registry kits_from_table)"] = "; ".join(p["lines"]) or "none"
    if told:
        report["kits: the registry's own entries over the table's"] = "; ".join(told)
    text = kitplan.text(p, f"{c['media']} from {Path(zp).name}")
    if told:
        text += "\nThe registry's own entries over it:\n" + "".join(f"  {t}\n" for t in told)
        text += "\nThe block built:\n" + json.dumps(kits, indent=1) + "\n"
    return kits, text


def offered_slots(kits):
    """The registry's kit slot entries the car offers: an entry with "offer": false is left out of the model and
    the rows (the slot keeps only its stock part and stock row, as a car with no kit there)."""
    return [k for k in kits.get("slots", []) if k.get("offer", True)]


def kit_parts_of(kits):
    """[(slot entry, FM4 part names)] of the registry's offered kit slots, the roll cage last."""
    out = [(k, k["part"].split(",")) for k in offered_slots(kits)]
    if kits.get("roll_cage"):
        out.append((kits["roll_cage"], [kits["roll_cage"]["part"]]))
    return out


def kit_file_bases(kits):
    """The FM2023 part files the registry's kits use (lower case, without a [material] filter)."""
    out = set()
    for k, _ in kit_parts_of(kits):
        for spec in k.get("add", []):
            out.add(spec.split("[")[0].lower())
        for a, b in (k.get("replace") or {}).items():
            out.add(b.lower())
    return out


def _tri_key(t):
    """A triangle's corners, rounded to 0.5 mm and sorted: the same triangle in two FM2023 files."""
    return tuple(sorted(tuple(round(c * 2000) for c in p) for p in t.p))


def inside_face_copies(pieces, spec, report):
    """Registry "inside_faces" {"files": [FM2023 part files], "near": FM2023 part file, "margin_m"}: inward-facing copies
    (reversed winding and normals, the same material, swatch and livery coordinates) of the files'
    triangles whose centre lies within the `near` file's bounding box grown by margin_m, at every LOD.
    FM4 culls back faces: an intake's side wall is the bumper's single-sided skin, so seen from inside
    through its grille it showed the ground. "black": true copies the files' black (FM4 `black`)
    triangles too, left out otherwise: the W16 hypercar's intake back walls are FM2023's single-sided
    `frame`, and with them left out the ground still showed through its lower grille from above."""
    files = {f.lower() for f in spec["files"]}
    black = bool(spec.get("black"))
    near, margin = spec["near"].lower(), float(spec.get("margin_m", 0.05))
    pts = [p for key, (levels, tris) in pieces.lists.items() if isinstance(key[3], tuple) and key[3][0] == near
           for t in tris for p in t.p]
    if not pts:
        raise ConvError(f"inside_faces: no triangles of {near}")
    lo = [min(p[k] for p in pts) - margin for k in range(3)]
    hi = [max(p[k] for p in pts) + margin for k in range(3)]
    n = 0
    for key, (levels, tris) in list(pieces.lists.items()):
        if not (isinstance(key[3], tuple) and key[3][0] in files) or (key[1] == "black" and not black) or not tris:
            continue
        back = []
        for t in tris:
            c = t.centroid()
            if not all(lo[k] <= c[k] <= hi[k] for k in range(3)):
                continue
            g = Tri((t.p[0], t.p[2], t.p[1]), t.src, t.ao)
            g.n = [tuple(-v for v in t.n[i]) for i in (0, 2, 1)] if t.n else None
            g.uv = (t.uv[0], t.uv[2], t.uv[1]) if t.uv else None
            g.liv = (t.liv[0], t.liv[2], t.liv[1]) if t.liv else None
            g.uv1 = (t.uv1[0], t.uv1[2], t.uv1[1]) if t.uv1 else None
            g.uv0 = (t.uv0[0], t.uv0[2], t.uv0[1]) if t.uv0 else None
            g.dmg = (t.dmg[0], t.dmg[2], t.dmg[1]) if t.dmg else None
            g.mat, g.swatch = t.mat, t.swatch
            back.append(g)
        if back:
            pieces.put(key[0], key[1], key[2], key[3] + ("inside",), sorted(levels), back)
            n += len(back)
    report["inside faces"] = f"{n} inward-facing copies of {sorted(files)} round {near} (+{margin} m)"


# Registry "black_insides": FM4's own
# cars close their intakes with front-facing duct walls, a black inner shell and bumperFrameF / R parts, while FM2023's and
# FM7's bumpers are single-sided skins with nothing behind, and FM4 culls back faces on every car draw, so the ground
# showed through the intakes and vents.  On by default from offer
# BLACK_INSIDES_FROM_OFFER; the ports before it only with the key (earlier ports are kept as they are)
BLACK_INSIDES_FROM_OFFER = 3122
BLACK_INSIDE_RGBA = (13, 13, 13, 255)
# the zones copied: the lower BLACK_INSIDE_ZONE[0] m off the car's lowest point, within
# BLACK_INSIDE_ZONE[1] m of its front and rear ends (the survey's: the body's vents round the bumpers)
BLACK_INSIDE_ZONE = (0.6, 0.9)
# the levels copied: LOD0 (the player's car, the garage, photos) and LOD1 (cars close by); further off a gap is too small
BLACK_INSIDE_LODS = {0, 1}
BLACK_INSIDE_SKIP_PARTS = ("interior", "steering_wheel", "seat", "a_pillar", "cagerace", "undercarriage", "glass",
                           "headlight", "taillight", "mirror", "speed_", "wheel", "caliper", "rotor", "exhaust", "hood",
                           "trunk")
# see-through and lit materials (black_glass, an opaque gloss black, is copied)
BLACK_INSIDE_CLEAR = {"glass", "glass_clear", "glass_red", "detail_glass_clear", "detail_glass_red", "window", "window_lod0",
                      "black_glass_window"}
BLACK_INSIDE_SKIP_MATS = ("light", "mirror", "gauge", "screen")


def black_inside_copies(pieces, report, zone_skip=()):
    """Inward-facing copies (reversed winding and normals) of the outside triangles within the bumper zones
    (BLACK_INSIDE_ZONE), at BLACK_INSIDE_LODS, kits included: in FM4's `black` whatever the face's own material (FM4's
    ducts and shells are black; the car's darkest black swatch, so the sheets keep their cells), grilles in their own
    cut-out material.  Glass, lamps, mirrors, wheels, exhausts, the lids, the cabin and the floor part
    (undercarriagea, the drop-shadow caster) are left out, and so are copies already made (inside_faces, grille
    backings); a bumper's own undertray is copied (from above, through a grille, it closes the intake).  One list
    per part, material and set of levels.  zone_skip: parts left out of the zones and the black swatch (the kits under
    registry kits_keep_stock_layout), their triangles copied as the others'."""
    def skip(key):
        part, mat = key[0].lower(), key[1].lower()
        return (part.startswith(BLACK_INSIDE_SKIP_PARTS) or mat in BLACK_INSIDE_CLEAR
                or any(s in mat for s in BLACK_INSIDE_SKIP_MATS)
                or (isinstance(key[3], tuple) and key[3][-1:] in (("inside",), ("backing",), ("black_inside",))))
    from itertools import chain
    pts = list(chain.from_iterable(map(_tri_p, chain.from_iterable(
        tris for key, (levels, tris) in pieces.lists.items() if 0 in levels and tris and not skip(key)
        and key[0] not in zone_skip))))
    if not pts:
        return
    if set(map(len, pts)) == {3}:
        co = list(chain.from_iterable(pts))           # x, y, z after each other: the min / max over slices
        lo_y = min(co[1::3])
        lo_z, hi_z = min(co[2::3]), max(co[2::3])
    else:
        lo_y = min(p[1] for p in pts)
        lo_z, hi_z = min(p[2] for p in pts), max(p[2] for p in pts)
    h, d = BLACK_INSIDE_ZONE
    blacks = [key[2] for key, (levels, tris) in pieces.lists.items() if key[1] == "black" and tris and 0 in levels
              and not skip(key) and key[0] not in zone_skip and isinstance(key[2], tuple) and len(key[2]) == 4]
    black_sw = min(blacks, key=lambda s: (sum(s[:3]), s)) if blacks else BLACK_INSIDE_RGBA
    groups = OrderedDict()
    n = Counter()
    for key, (levels, tris) in list(pieces.lists.items()):
        lv = set(levels) & BLACK_INSIDE_LODS
        if not tris or not lv or skip(key):
            continue
        grille = key[1].lower().startswith("grille")
        for t in tris:
            c = t.centroid()
            if not (c[1] < lo_y + h and (c[2] < lo_z + d or c[2] > hi_z - d)):
                continue
            g = Tri((t.p[0], t.p[2], t.p[1]), t.src, (t.ao[0], t.ao[2], t.ao[1]) if t.ao else None)
            if t.n and len(t.n) == 3 and len(t.n[0]) == len(t.n[1]) == len(t.n[2]) == 3:
                n0, n1, n2 = t.n[0], t.n[2], t.n[1]
                g.n = [(-n0[0], -n0[1], -n0[2]), (-n1[0], -n1[1], -n1[2]), (-n2[0], -n2[1], -n2[2])]
            else:
                g.n = [tuple(-v for v in t.n[i]) for i in (0, 2, 1)] if t.n else None
            g.dmg = (t.dmg[0], t.dmg[2], t.dmg[1]) if t.dmg else None
            if grille:
                g.uv = (t.uv[0], t.uv[2], t.uv[1]) if t.uv else None
                g.uv0 = (t.uv0[0], t.uv0[2], t.uv0[1]) if t.uv0 else None
                g.uv1 = (t.uv1[0], t.uv1[2], t.uv1[1]) if t.uv1 else None
                g.mat, g.swatch = t.mat, t.swatch
                gk = (key[0], key[1], key[2], frozenset(lv))
            else:
                g.mat, g.swatch = "black", black_sw
                gk = (key[0], "black", black_sw, frozenset(lv))
            groups.setdefault(gk, []).append(g)
            n[key[0]] += 1
    for (part, mat, sw, levels), back in groups.items():
        pieces.put(part, mat, sw, ("black_inside", mat, tuple(sorted(levels)), "black_inside"), sorted(levels), back)
    report["black insides"] = (f"{sum(n.values())} inward-facing copies (black; grilles their own), zones "
                               f"y < {lo_y + h:.3f}, z < {lo_z + d:.3f} or > {hi_z - d:.3f}: " +
                               ", ".join(f"{k} {v}" for k, v in n.items()))


def kit_reshape(pieces, stocks, part, spec, put, report):
    """Registry kit slot "reshape": a kit made from reshaped copies of the slot's stock pieces (FM4 model space, +z rear,
    y up; every height measured off the car's own parts), for a body variant FM2023 does not model (an engine lid
    without its ducktail, a vent turned into a mesh panel).  Copies come from the stock part's own lists only.
      lip    {"file", "edge_over", "edge_gap_m", "slope"}: copies of `file` whose top, column by column (1 cm in x),
             follows a straight slope `slope` (m of height per m forward) down to an edge `edge_gap_m` above the top
             of `edge_over`; heights above that file's top are scaled toward it where the stock top stands higher
             (the rear face shortens), the rest of the panel unchanged; "side_taper_m" fades the lowering out toward
             the panel's sides
      panel  {"outline", "rim", "keep", "mesh", "recess_m", "wall_m"}: `outline`'s triangles left out but for the
             materials in `keep`; in their place a panel over its plan outline (convex hull), its edge on a smooth
             surface fitted to `rim`'s points round the outline, sunk `recess_m` beyond a `wall_m` wall, in
             `outline`'s own dark material, under a copy 3 mm above in `mesh`'s grille material; "lift": files (a
             lamp standing in the vent) copied with the kept materials, raised to sit `lift_gap_m` on the panel
      copy   [file, ...]: plain copies of more stock files"""
    import numpy as np

    def entries(base):
        return [(key, levels, tris) for key, (levels, tris) in list(pieces.lists.items())
                if key[0] in stocks and isinstance(key[3], tuple) and key[3][0] == base.lower() and tris]

    def lod0_points(base):
        return np.array([p for _, lv, tris in entries(base) if 0 in lv for t in tris for p in t.p])

    def clone(t, p):
        g = Tri(tuple(tuple(q) for q in p), t.src, t.ao)
        g.uv, g.uv0, g.uv1, g.liv, g.dmg, g.mat, g.swatch = t.uv, t.uv0, t.uv1, t.liv, t.dmg, t.mat, t.swatch
        return g
    notes = []
    for base in spec.get("copy", []):
        for key, levels, tris in entries(base):
            pieces.lists[(part,) + key[1:3] + (key[3] + ("reshape-copy",),)] = [set(levels), list(tris)]
    lip = spec.get("lip")
    if lip:
        P = lod0_points(lip["file"])
        strip_top = float(lod0_points(lip["edge_over"])[:, 1].max())
        y_edge = strip_top + float(lip["edge_gap_m"])
        slope = float(lip["slope"])
        xb = np.round(P[:, 0] / 0.01).astype(int)
        zb = np.round(P[:, 2] / 0.01).astype(int)
        edge, top = {}, {}
        for a, b, y, z in zip(xb, zb, P[:, 1], P[:, 2]):
            edge[a] = max(edge.get(a, -9.0), z)
            top[(a, b)] = max(top.get((a, b), -9.0), y)
        cols = np.array(sorted(edge))

        def top_at(a, b):
            # the column's top at this z: its own bin, else the nearest filled bin in z, smoothed over +-1 bin
            vals = [top[(a, bb)] for bb in (b - 1, b, b + 1) if (a, bb) in top]
            if vals:
                return sum(vals) / len(vals)
            near = [bb for (aa, bb) in top if aa == a]
            return top[(a, min(near, key=lambda bb: abs(bb - b)))] if near else None
        moved, n = 0.0, 0
        x_side = float(np.abs(P[:, 0]).max())
        taper = float(lip.get("side_taper_m", 0.0))
        for key, levels, tris in entries(lip["file"]):
            out = []
            for t in tris:
                p = []
                for x, y, z in t.p:
                    a = int(cols[np.abs(cols - round(x / 0.01)).argmin()])
                    tp = top_at(a, int(round(z / 0.01)))
                    target = y_edge + slope * max(0.0, edge[a] - z)
                    if tp is not None and tp > target and y > strip_top and tp > strip_top:
                        y2 = strip_top + (y - strip_top) * (target - strip_top) / (tp - strip_top)
                        if taper > 0:
                            # the lowering fades out over `side_taper_m` toward the lid's sides (its corners stay
                            # flush with the fenders beside them)
                            w = min(1.0, max(0.0, (x_side - abs(x)) / taper))
                            y2 = y - (y - y2) * w * w * (3 - 2 * w)
                        moved = max(moved, y - y2)
                        y = y2
                    p.append((x, y, z))
                out.append(clone(t, p))
            smooth_normals_subset(out, out)
            for g in out:
                put(part, key[1], key[2], key[3] + ("reshape-lip",), levels, g)
            n += len(out)
        notes.append(f"lip: {lip['file']} {n} triangles, edge {y_edge:.4f} ({lip['edge_gap_m']} m over {lip['edge_over']}'s "
                     f"top {strip_top:.4f}), slope {slope}, lowered at most {moved * 100:.1f} cm")
    pan = spec.get("panel")
    if pan:
        keep = {m.lower() for m in pan.get("keep", [])}
        V = lod0_points(pan["outline"])
        hull = _hull([(round(float(x), 4), round(float(z), 4)) for x, _, z in V])
        # the hull resampled every 2 cm along its edges
        ring = []
        for i, a in enumerate(hull):
            b = hull[(i + 1) % len(hull)]
            steps = max(1, int(math.dist(a, b) / 0.02))
            ring += [(a[0] + (b[0] - a[0]) * s / steps, a[1] + (b[1] - a[1]) * s / steps) for s in range(steps)]
        cx, cz = sum(p[0] for p in ring) / len(ring), sum(p[1] for p in ring) / len(ring)
        R = lod0_points(pan["rim"])
        hx = np.array(ring)

        def dist_out(x, z):
            # distance of a point outside the hull (0 inside): to the nearest resampled edge point
            return float(np.min(np.hypot(hx[:, 0] - x, hx[:, 1] - z)))
        near = np.array([dist_out(x, z) < 0.03 for x, _, z in R])
        Q = R[near]
        A = np.c_[np.ones(len(Q)), Q[:, 0], Q[:, 2], Q[:, 0] ** 2, Q[:, 0] * Q[:, 2], Q[:, 2] ** 2]
        coef, *_ = np.linalg.lstsq(A, Q[:, 1], rcond=None)
        res = float(np.abs(A @ coef - Q[:, 1]).max())

        def surf(x, z):
            return float(coef @ [1.0, x, z, x * x, x * z, z * z])
        recess, wall = float(pan["recess_m"]), float(pan["wall_m"])
        fracs = [1.0, 0.99, 0.975, 0.96, 0.94, 0.9, 0.8, 0.65, 0.5, 0.35, 0.2, 0.08, 0.0]
        grid = []
        for (x, z) in ring:
            col = []
            for f in fracs:
                px, pz = cx + (x - cx) * f, cz + (z - cz) * f
                d = (1 - f) * math.hypot(x - cx, z - cz)
                s = min(1.0, d / wall)
                col.append((px, surf(px, pz) - recess * s * s * (3 - 2 * s), pz, d >= wall))
            grid.append(col)
        dark = next((t for _, lv, tris in entries(pan["outline"]) for t in tris
                     if t.src.name.lower() not in keep), None)
        mesh_t = next((t for _, lv, tris in entries(pan["mesh"]) for t in tris), None)
        gen = {"panel": [], "mesh": []}
        for i in range(len(grid)):
            c0, c1 = grid[i], grid[(i + 1) % len(grid)]
            for j in range(len(fracs) - 1):
                quad = (c0[j], c1[j], c1[j + 1], c0[j + 1])
                for tri in ((quad[0], quad[1], quad[2]), (quad[0], quad[2], quad[3])):
                    p = [(q[0], q[1], q[2]) for q in tri]
                    g = Tri(p, dark.src)
                    if g.fn is None:
                        continue
                    if g.fn[1] < 0:                  # face up (+y)
                        g = Tri([p[0], p[2], p[1]], dark.src)
                    gen["panel"].append(g)
                    if all(q[3] for q in tri):
                        m = Tri([(q[0], q[1] + 0.003, q[2]) for q in g.p], mesh_t.src)
                        gen["mesh"].append(m)
        lv_all = [0, 1, 2, 3, 4, 5]
        for kind, tris in gen.items():
            smooth_normals_subset(tris, tris)
            src_t = dark if kind == "panel" else mesh_t
            got = fm4_material(src_t.src, part, 0, False)
            got1 = fm4_material(src_t.src, part, 1, False)
            for g in tris:
                put(part, got[0], got[1], ("reshape-" + kind, 0), [0], g)
                put(part, got1[0], got1[1], ("reshape-" + kind, 1), lv_all[1:], g)
        # pieces standing in the panel (a third brake lamp, its lens, the kept frame round it) lifted so their lowest
        # point sits `lift_gap_m` above the panel's sunk face under them ("lift": files; the kept materials go with them)
        lift = [b.lower() for b in pan.get("lift", [])]
        groups = [(key, levels, [t for t in tris if t.src.name.lower() in keep]) for key, levels, tris
                  in entries(pan["outline"])]
        groups += [(key, levels, tris) for b in lift for key, levels, tris in entries(b)]
        dy = 0.0
        if lift:
            L = np.array([p for _, lv, tris in groups if 0 in lv for t in tris for p in t.p])
            if len(L):
                # the panel's sunk face under every point of the lifted pieces (the panel is crowned: highest mid-car)
                dy = max(0.0, max(surf(x, z) - recess for x, _, z in L) + float(pan.get("lift_gap_m", 0.002))
                         - float(L[:, 1].min()))
        kept = 0
        for key, levels, tris in groups:
            if not tris:
                continue
            own = [clone(t, [(x, y + dy, z) for x, y, z in t.p]) for t in tris] if dy else list(tris)
            for g, t in zip(own, tris):
                g.n = t.n
            pieces.lists[(part,) + key[1:3] + (key[3] + ("reshape-keep",),)] = [set(levels), own]
            kept += len(own)
        if lift:
            notes.append(f"lifted {lift} and the kept materials {dy * 100:.1f} cm onto the panel")
        notes.append(f"panel: over {pan['outline']}'s outline ({len(hull)} hull points, {len(ring)} resampled), its "
                     f"edge on a surface fitted to {len(Q)} of {pan['rim']}'s points (worst {res * 1000:.1f} mm), sunk "
                     f"{recess} m beyond a {wall} m wall: {len(gen['panel'])} triangles, mesh {len(gen['mesh'])} "
                     f"({mesh_t.src.name}); {pan['outline']} kept: {sorted(keep)} {kept} triangles")
    report[f"kit {part} reshaped"] = "; ".join(notes)


# Registry "exterior_replace": the visible exterior from another model (its own triangles, made
# ready outside this converter as lod0-5.npz in FM2023's car space: P triangles, K kind index into `kinds`, piece ids;
# field.npz / lamps.json a displacement fitting the source's remaining parts to it), the source car supplying the rest.
# The source's exterior files not kept are dropped after serving as the transfer source: each new triangle takes its
# FM4 part, livery layout (LIVERY_UVSET) and full-damage offset from the nearest source faces (LOD0, after the fit);
# its AO is baked on its own shape (_ext_bake_ao).
EXT_ISLAND_SPLITS = 2            # a paint triangle over two livery islands is cut in four up to this many times
EXT_PIECE_MAJORITY = 3000        # pieces of fewer triangles take one FM4 part (the most common among their faces)
EXT_LIVERY_FAR = 0.02            # metres: a paint triangle farther than this from the source's paint (a shape the source
                                 # lacks: the lid over an intake grille, a wing of another form) takes a region layout
EXT_LIVERY_RING = 0.12           # metres: the source paint round such a region that chooses and fits its layout
EXT_CREASE_DEG = 30.0            # the new faces' normals: smoothed over faces within this angle, area-weighted
                                 # (a coarse model's big panel faces keep their own normal; at 40 degrees,
                                 # angle-weighted, half the big faces of the rear bumper bent over 10 degrees
                                 # toward a vent or recess - hard-edged patches and lumpy reflections in game)


def _ext_closest(P, A, B, C):
    """Closest points on triangles (A, B, C) to points P (all (n, 3)) and their barycentric weights (Ericson 5.1.5)."""
    import numpy as np
    ab, ac, ap = B - A, C - A, P - A
    d1, d2 = (ab * ap).sum(1), (ac * ap).sum(1)
    bp = P - B
    d3, d4 = (ab * bp).sum(1), (ac * bp).sum(1)
    cp = P - C
    d5, d6 = (ab * cp).sum(1), (ac * cp).sum(1)
    va, vb, vc = d3 * d6 - d5 * d4, d5 * d2 - d1 * d6, d1 * d4 - d3 * d2
    w = np.zeros((len(P), 3))
    den = va + vb + vc
    den = np.where(np.abs(den) < 1e-30, 1e-30, den)
    v_, w_ = vb / den, vc / den
    w[:] = np.c_[1 - v_ - w_, v_, w_]
    with np.errstate(divide="ignore", invalid="ignore"):
        # Ericson's tests apply first to last (A, B, AB, C, AC, BC); written last to first, so the first applicable wins
        m = (va <= 0) & ((d4 - d3) >= 0) & ((d5 - d6) >= 0)
        t = np.clip((d4 - d3) / ((d4 - d3) + (d5 - d6)), 0, 1)
        w[m] = np.c_[np.zeros_like(t), 1 - t, t][m]
        m = (vb <= 0) & (d2 >= 0) & (d6 <= 0)
        t = np.clip(d2 / (d2 - d6), 0, 1)
        w[m] = np.c_[1 - t, np.zeros_like(t), t][m]
        w[(d6 >= 0) & (d5 <= d6)] = (0, 0, 1)
        m = (vc <= 0) & (d1 >= 0) & (d3 <= 0)
        t = np.clip(d1 / (d1 - d3), 0, 1)
        w[m] = np.c_[1 - t, t, np.zeros_like(t)][m]
        w[(d3 >= 0) & (d4 <= d3)] = (0, 1, 0)
        w[(d1 <= 0) & (d2 <= 0)] = (1, 0, 0)
    Q = A * w[:, :1] + B * w[:, 1:2] + C * w[:, 2:3]
    return Q, w


class _ExtNearest:
    """Nearest triangle of a set to query points: triangles hashed by their bounding boxes on a grid."""

    def __init__(self, tris, cell=0.04):
        import numpy as np
        self.tris = tris
        T = np.array([t.p for t in tris], float).reshape(-1, 3, 3)
        self.A, self.B, self.C = T[:, 0], T[:, 1], T[:, 2]
        self.cell = cell
        self.grid = defaultdict(list)
        lo = np.floor(T.min(1) / cell).astype(int)
        hi = np.floor(T.max(1) / cell).astype(int)
        for i in range(len(T)):
            for x in range(lo[i, 0] - 1, hi[i, 0] + 2):
                for y in range(lo[i, 1] - 1, hi[i, 1] + 2):
                    for z in range(lo[i, 2] - 1, hi[i, 2] + 2):
                        self.grid[(x, y, z)].append(i)

    def query(self, P):
        """(index, weights (3), distance) per point; index -1 where nothing is within about a cell."""
        import numpy as np
        P = np.asarray(P, float)
        idx = np.full(len(P), -1)
        wts = np.zeros((len(P), 3))
        dist = np.full(len(P), np.inf)
        keys = np.floor(P / self.cell).astype(int)
        by = defaultdict(list)
        for i, k in enumerate(map(tuple, keys)):
            by[k].append(i)
        for k, qs in by.items():
            cand = self.grid.get(k)
            if not cand:
                continue
            qs = np.array(qs)
            cand = np.array(cand)
            nq, nc = len(qs), len(cand)
            Pq = np.repeat(P[qs], nc, 0)
            ci = np.tile(cand, nq)
            Q, w = _ext_closest(Pq, self.A[ci], self.B[ci], self.C[ci])
            d = np.linalg.norm(Q - Pq, axis=1).reshape(nq, nc)
            j = d.argmin(1)
            idx[qs] = cand[j]
            dist[qs] = d[np.arange(nq), j]
            wts[qs] = w.reshape(nq, nc, 3)[np.arange(nq), j]
        return idx, wts, dist


def _ext_far_livery(faces, src_paint, paint_cen, island, stats):
    """The livery layout of new paint faces lying apart from the source's paint: each connected region of them (shared
    corners) takes one livery island - the one with the most area among the source paint faces within EXT_LIVERY_RING
    of it - mapped by a least-squares affine fit of that island's corners there (position -> livery UV): the island
    stretched over the region, one clean layout instead of a patchwork of nearest faces."""
    import numpy as np
    if not faces or not src_paint:
        stats["paint triangles with no livery source"] += len(faces)
        return
    parent = list(range(len(faces)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    seen = {}
    for i, t in enumerate(faces):
        for p in t.p:
            k = _key(p)
            if k in seen:
                ra, rb = find(seen[k]), find(i)
                if ra != rb:
                    parent[rb] = ra
            else:
                seen[k] = i
    groups = defaultdict(list)
    for i in range(len(faces)):
        groups[find(i)].append(i)
    areas = np.array([g.area for g in src_paint])
    isl = np.array(island)
    for members in groups.values():
        C = np.array([faces[i].centroid() for i in members])
        d = np.full(len(paint_cen), np.inf)
        for s in range(0, len(C), 64):
            d = np.minimum(d, np.linalg.norm(paint_cen[None] - C[s:s + 64, None], axis=2).min(0))
        ring = np.nonzero(d <= EXT_LIVERY_RING)[0]
        if len(ring) == 0:
            ring = np.argsort(d)[:32]
        weight = Counter()
        for j in ring:
            weight[int(isl[j])] += float(areas[j])
        il = weight.most_common(1)[0][0]
        sel = [int(j) for j in ring if isl[j] == il]
        X = np.array([p for j in sel for p in src_paint[j].p], float)
        Y = np.array([q for j in sel for q in src_paint[j].liv], float)
        coef = np.linalg.lstsq(np.c_[X, np.ones(len(X))], Y, rcond=1e-6)[0]
        for i in members:
            faces[i].liv = tuple(tuple(float(x) for x in np.r_[p, 1.0] @ coef) for p in faces[i].p)
        stats["paint triangles laid out from a neighbouring livery island"] += len(members)
        stats["such regions"] += 1


EXT_AO_VOXEL = 0.01              # metres: the occupancy grid the AO rays march through
EXT_AO_DIRS = 48                 # rays per vertex (cosine-weighted hemisphere, a fixed spiral)
EXT_AO_START = 0.03              # metres up the normal where the rays start (past the surface's own voxels)
EXT_AO_SMOOTH = 2                # passes of averaging each corner with its neighbours (the rays' voxel noise)
EXT_AO_REACH = 0.40              # metres: the farthest an occluder counts
EXT_AO_MATCH = 0.003             # metres: a vertex within this of a source face (normals within 18 deg) calibrates


def _ext_livery_refit(added, e, to_src, stats):
    """Registry exterior_replace "livery_refit" [{"parts": [FM4 parts], "box": [x0, y0, z0, x1, y1, z1] (source car space),
    "min_up": a face's normal y at least this (default 0.25), "tol": texels (default 1.0), "far": texels (default 64)}]:
    the new paint faces of those parts facing up in the box take their livery layout from one smooth map of plan position,
    u, v = a cubic in (x, z) fitted (robustly) to their own corners at LOD0.  Each new face takes its layout from the
    nearest source face's plane, and where the source's panel differs (a panel of the other model's own over the source's
    vents and walls) neighbouring faces land a few texels apart: stripe edges baked on the sheet saw-tooth and smear (the
    manual car's lid beside its cover).  A face is refitted when a corner lies over `tol` and under `far` texels off the map
    (beyond `far` a face belongs to another island: left alone)."""
    import numpy as np
    parts = {p.lower() for p in e["parts"]}
    box = e["box"]
    min_up, tol, far = float(e.get("min_up", 0.25)), float(e.get("tol", 1.0)), float(e.get("far", 64.0))
    tex = 2048.0                                  # texels across the LOD0 sheet (nodamage_lod0)

    def faces(lvl):
        out = []
        for part, levels in added.items():
            if part.lower() not in parts:
                continue
            for t in levels.get(lvl, ()):
                if t.src.family != "paint" or not t.liv or t.fn is None or t.fn[1] < min_up:
                    continue
                c = to_src(t.centroid())
                if all(box[k] <= c[k] <= box[k + 3] for k in range(3)):
                    out.append(t)
        return out

    def design(pts):
        s = np.array([to_src(p) for p in pts], float)
        x, z = s[:, 0], s[:, 2]
        return np.stack([np.ones(len(x)), x, z, x * x, x * z, z * z, x ** 3, z ** 3, x * x * z, x * z * z], 1)
    base = faces(0)
    if len(base) < 20:
        raise ConvError(f"registry exterior_replace livery_refit: {len(base)} faces of {sorted(parts)} in its box")
    A = design([p for t in base for p in t.p])
    UV = np.array([c for t in base for c in t.liv], float) * tex
    w = np.ones(len(A))
    for _ in range(8):
        cf, *_ = np.linalg.lstsq(A * w[:, None], UV * w[:, None], rcond=None)
        r = np.linalg.norm(A @ cf - UV, axis=1)
        w = (r < max(2.0 * tol, 3.0 * np.percentile(r, 60))).astype(float)
    n_fit, worst = 0, 0.0
    for lvl in sorted({l for levels in added.values() for l in levels}):
        for t in faces(lvl):
            fit = design(t.p) @ cf
            dev = np.linalg.norm(fit - np.array(t.liv, float) * tex, axis=1).max()
            if tol < dev < far:
                t.liv = tuple(tuple(float(v) / tex for v in q) for q in fit)
                n_fit += 1
                worst = max(worst, dev)
    rr = r[w > 0]
    stats[f"livery_refit {','.join(sorted(parts))}: faces refitted (all levels; fit residual p50 / p95 "
          f"{np.percentile(rr, 50):.2f} / {np.percentile(rr, 95):.2f} texels; largest move {worst:.1f})"] = n_fit


def _ext_bake_ao(tris, occluders, near_all, src_all, stats, k=None):
    """Per-corner AO of the new faces from their own shape: rays over the hemisphere round each corner's normal,
    marched through a voxel grid of the car's outside faces (LOD0); the open fraction, then scaled to the source's
    strength: 1 - k (1 - open), k fitted on corners lying on a source face (where the source's AO is the shape's; LOD0,
    then passed on), floored at AO_MIN.  Returns k."""
    import numpy as np
    if not tris:
        return k
    vs = EXT_AO_VOXEL
    T = np.array([t.p for t in occluders if t.fn is not None], float)
    lo = T.reshape(-1, 3).min(0) - EXT_AO_REACH
    dims = np.ceil((T.reshape(-1, 3).max(0) + EXT_AO_REACH - lo) / vs).astype(int) + 1
    occ = np.zeros(dims, bool)
    # the faces as points no farther apart than a third of a voxel (no gaps a ray could pass; no dilation, which
    # thickened the panels so grazing rays struck their own panel: grey blotches on open panels)
    edge = np.max([np.linalg.norm(T[:, a] - T[:, b], axis=1) for a, b in ((0, 1), (1, 2), (2, 0))], axis=0)
    nseg = np.clip(np.ceil(edge / (vs * 0.35)).astype(int), 1, 256)
    for n in np.unique(nseg):
        sel = T[nseg == n]
        i, j = np.meshgrid(np.arange(n + 1), np.arange(n + 1), indexing="ij")
        keep = (i + j) <= n
        w1, w2 = (i[keep] / n), (j[keep] / n)
        W = np.stack([1 - w1 - w2, w1, w2], 1)                      # (G, 3)
        for s in range(0, len(sel), max(1, 400000 // len(W))):
            pts = np.einsum("gk,tkc->tgc", W, sel[s:s + max(1, 400000 // len(W))]).reshape(-1, 3)
            ix = np.floor((pts - lo) / vs).astype(int)
            occ[ix[:, 0], ix[:, 1], ix[:, 2]] = True
    # the corners, one ray set per position and normal
    key_of, P, N = {}, [], []
    for t in tris:
        for c in range(3):
            kk = (_key(t.p[c]), tuple(round(x, 3) for x in t.n[c]))
            if kk not in key_of:
                key_of[kk] = len(P)
                P.append(t.p[c])
                N.append(t.n[c])
    P, N = np.array(P, float), np.array(N, float)
    N /= np.linalg.norm(N, axis=1)[:, None] + 1e-12
    # a fixed cosine-weighted hemisphere (spiral), turned onto each normal
    k_ = np.arange(EXT_AO_DIRS) + 0.5
    r = np.sqrt(k_ / EXT_AO_DIRS)
    ph = k_ * math.pi * (3 - math.sqrt(5))
    H = np.stack([r * np.cos(ph), r * np.sin(ph), np.sqrt(1 - r * r)], 1)          # z = up the normal
    up = np.where(np.abs(N[:, 2:3]) < 0.9, np.array([[0.0, 0.0, 1.0]]), np.array([[1.0, 0.0, 0.0]]))
    U = np.cross(up, N)
    U /= np.linalg.norm(U, axis=1)[:, None]
    V = np.cross(N, U)
    steps = np.r_[np.arange(0.0, 0.12, vs), np.arange(0.12, EXT_AO_REACH + 1e-9, 2 * vs)]
    opened = np.zeros(len(P))
    for s in range(0, len(P), 2048):
        u, v, n = U[s:s + 2048], V[s:s + 2048], N[s:s + 2048]
        p = P[s:s + 2048] + n * EXT_AO_START            # off the surface along the normal: a grazing ray clears it too
        D = (H[None, :, 0:1] * u[:, None] + H[None, :, 1:2] * v[:, None] + H[None, :, 2:3] * n[:, None])
        hit = np.zeros(D.shape[:2], bool)
        for dist in steps:
            ix = np.floor((p[:, None] + D * dist - lo) / vs).astype(int)
            inside = ((ix >= 0) & (ix < dims)).all(2)
            ixc = np.clip(ix, 0, dims - 1)
            hit |= inside & occ[ixc[..., 0], ixc[..., 1], ixc[..., 2]]
        opened[s:s + 2048] = 1.0 - hit.mean(1)
    # averaged with the corners it shares an edge with (same surface: position and normal keys), EXT_AO_SMOOTH times
    ea, eb = [], []
    for t in tris:
        ids = [key_of[(_key(t.p[c]), tuple(round(x, 3) for x in t.n[c]))] for c in range(3)]
        for c in range(3):
            ea.append(ids[c])
            eb.append(ids[(c + 1) % 3])
    ea, eb = np.array(ea + eb), np.array(eb + ea)
    deg = np.bincount(ea, minlength=len(P)).astype(float)
    for _ in range(EXT_AO_SMOOTH):
        acc = np.bincount(ea, weights=opened[eb], minlength=len(P))
        opened = 0.5 * opened + 0.5 * np.where(deg > 0, acc / np.maximum(deg, 1), opened)
    # the source's strength: corners on a source face (within EXT_AO_MATCH, normals agreeing) carry its AO
    if k is None:
        ii, ww, dd = near_all.query(P)
        ref, mine = [], []
        for j in np.nonzero(dd <= EXT_AO_MATCH)[0]:
            g = src_all[ii[j]]
            if g.ao and dot(g.fn, tuple(N[j])) >= 0.95:
                ref.append(sum(ww[j][c] * g.ao[c] for c in range(3)))
                mine.append(opened[j])
        if len(ref) >= 100:
            a, b = 1.0 - np.array(ref), 1.0 - np.array(mine)
            k = float((a * b).sum() / max(1e-9, (b * b).sum()))
        else:
            k = 1.0
        stats["AO scale to the source's"] = f"{k:.3f} (from {len(ref)} LOD0 corners on its faces)"
    ao = np.clip(1.0 - k * (1.0 - opened), AO_MIN, 1.0)
    for t in tris:
        t.ao = tuple(float(ao[key_of[(_key(t.p[c]), tuple(round(x, 3) for x in t.n[c]))]]) for c in range(3))
    stats["AO baked on the new shape: corners"] += len(P)
    return k


EXT_BADGE_LIFT = 0.0015          # metres a placed badge sits off the panel (flush, clear of z-fighting)
_TRI_ATTRS = (("uv", 2), ("uv0", 2), ("uv1", 2), ("liv", 2), ("dmg", 3), ("n", 3))


def _clip_tri_band(t, s_of, lo, hi):
    """The pieces of Tri t whose corners' s_of(point) lies within [lo, hi] (Sutherland-Hodgman on the band's two lines),
    every per-corner attribute interpolated; fan-triangulated, as Tris of t's material."""
    attrs = [(a, k) for a, k in _TRI_ATTRS if getattr(t, a) is not None]

    def vec(c):
        v = list(t.p[c]) + [t.ao[c] if t.ao else 1.0]
        for a, k in attrs:
            v += list(getattr(t, a)[c])
        return v
    poly = [vec(c) for c in range(3)]
    for side, lim in ((1, lo), (-1, hi)):
        out = []
        for i in range(len(poly)):
            a, b = poly[i], poly[(i + 1) % len(poly)]
            da, db = side * (s_of(a[:3]) - lim), side * (s_of(b[:3]) - lim)
            if da >= 0:
                out.append(a)
            if (da >= 0) != (db >= 0):
                f = da / (da - db)
                out.append([x + f * (y - x) for x, y in zip(a, b)])
        poly = out
        if len(poly) < 3:
            return []
    res = []
    for i in range(1, len(poly) - 1):
        cs = (poly[0], poly[i], poly[i + 1])
        g = Tri(tuple(tuple(c[:3]) for c in cs), t.src, tuple(c[3] for c in cs) if t.ao else None)
        if g.fn is None:
            continue
        o = 4
        for a, k in attrs:
            setattr(g, a, tuple(tuple(c[o:o + k]) for c in cs))
            o += k
        g.mat, g.swatch = t.mat, t.swatch
        res.append(g)
    return res


def _ext_place_badges(src, spec, added, to_fm4, stats):
    """Registry exterior_replace "badges": the source's emblem files moved onto the new shape - each {"file": base,
    "centre": [x, y, z] (the source car space), "width": metres, "keep": [u0, u1] (the share of the emblem's width kept,
    left to right: the shorter name out of the source's script)}; the emblem turned so its plane faces as the panel there and its reading
    direction stays (a rotation: never mirrored), scaled to the width, every corner seated EXT_BADGE_LIFT off the panel
    of its own level (its normal, AO and full-damage offset the panel's), in the FM4 part of the panel under it."""
    import numpy as np
    level_faces = defaultdict(list)                  # level -> [(new face, its FM4 part)]
    for part_, levels in added.items():
        for lvl_, ts_ in levels.items():
            level_faces[lvl_] += [(t_, part_) for t_ in ts_]
    for b in spec.get("badges", ()):
        base = b["file"].lower()
        if base not in src.files:
            raise ConvError(f"registry exterior_replace badges: no source file {b['file']}")
        part0, interior, meshes = src.files[base]
        lod0 = [t for _, lv, ts in meshes if "0" in lv for t in ts]
        if not lod0:
            raise ConvError(f"registry exterior_replace badges: {b['file']} has no LOD0 faces")
        P0 = np.array([p for t in lod0 for p in t.p])
        n0 = np.sum([np.array(t.fn) * t.area for t in lod0], axis=0)
        n0 /= np.linalg.norm(n0)
        h0 = np.array([1.0, 0.0, 0.0]) - n0[0] * n0
        h0 /= np.linalg.norm(h0)
        v0 = np.cross(n0, h0)
        s_all = (P0 - P0.mean(0)) @ h0
        smin, smax = s_all.min(), s_all.max()
        u0, u1 = b.get("keep", (0.0, 1.0))
        klo, khi = smin + u0 * (smax - smin), smin + u1 * (smax - smin)
        kept = [g for t in lod0 for g in _clip_tri_band(t, lambda p: float((np.array(p) - P0.mean(0)) @ h0), klo, khi)]
        Pk = np.array([p for t in kept for p in t.p])
        sk, tk = (Pk - P0.mean(0)) @ h0, (Pk - P0.mean(0)) @ v0
        c_src = P0.mean(0) + h0 * (sk.min() + sk.max()) / 2 + v0 * (tk.min() + tk.max()) / 2
        scale = b["width"] / max(1e-6, sk.max() - sk.min())
        # the emblem's own layering (overlapping letter quads a little apart along its normal) kept over the lift, so
        # seating every corner on the panel does not make them coplanar (z-fighting: one quad's clear part over the next)
        h_min = float(((Pk - c_src) @ n0).min())
        # the target: the panel round the centre (LOD0's new faces), its mean normal
        ct = np.array(to_fm4(tuple(b["centre"])))
        near = [(w, pt) for w, pt in level_faces.get(0, ()) if np.linalg.norm(np.array(w.centroid()) - ct) < max(0.05, b["width"] * 0.6)]
        if not near:
            raise ConvError(f"registry exterior_replace badges: no panel faces round {b['centre']}")
        nt = np.sum([np.array(w.fn) * w.area for w, _ in near], axis=0)
        nt /= np.linalg.norm(nt)
        ht = np.array([1.0, 0.0, 0.0]) - nt[0] * nt
        ht /= np.linalg.norm(ht)
        vt = np.cross(nt, ht)
        mid = Counter(pt for _, pt in near).most_common(1)[0][0]
        new_meshes = []
        n_out = 0
        for name, lv, ts in meshes:
            lvl = min(lv) if lv else "0"
            ts = [g for t in ts for g in _clip_tri_band(t, lambda p: float((np.array(p) - P0.mean(0)) @ h0), klo, khi)]
            panel = [w for w, _ in level_faces.get(int(lvl), ()) if np.linalg.norm(np.array(w.centroid()) - ct) < b["width"]]
            nearp = _ExtNearest(panel, cell=0.02) if panel else None
            out = []
            for t in ts:
                q = []
                for p in t.p:
                    d = np.array(p) - c_src
                    q.append(ct + scale * ((d @ h0) * ht + (d @ v0) * vt + (d @ n0) * nt))
                q = np.array(q)
                ns, aos, dms = [], [], []
                if nearp is not None:
                    ii, ww, _ = nearp.query(q)
                    for j in range(3):
                        if ii[j] >= 0:
                            w_ = panel[ii[j]]
                            on = sum(ww[j][k] * np.array(w_.p[k]) for k in range(3))
                            nn = norm(tuple(sum(ww[j][k] * np.array(w_.n[k]) for k in range(3)))) or w_.fn
                            h_ = float((np.array(t.p[j]) - c_src) @ n0) - h_min
                            q[j] = on + np.array(nn) * (EXT_BADGE_LIFT + max(0.0, h_))
                            ns.append(tuple(nn))
                            aos.append(sum(ww[j][k] * (w_.ao[k] if w_.ao else 1.0) for k in range(3)))
                            dms.append(tuple(sum(ww[j][k] * (w_.dmg[k][i] if w_.dmg else 0.0) for k in range(3))
                                             for i in range(3)))
                        else:
                            ns.append(tuple(nt))
                            aos.append(1.0)
                            dms.append((0.0, 0.0, 0.0))
                g = Tri(tuple(tuple(x) for x in q), t.src, tuple(aos) if aos else t.ao)
                if g.fn is None:
                    continue
                for a, _ in _TRI_ATTRS:
                    if a not in ("n", "dmg"):
                        setattr(g, a, getattr(t, a))
                g.mat, g.swatch = t.mat, t.swatch
                g.n = ns or [tuple(nt)] * 3
                if any(c for v in dms for c in v):
                    g.dmg = tuple(dms)
                out.append(g)
            n_out += len(out)
            new_meshes.append((name, lv, out))
        src.files[base] = (mid, interior, new_meshes)
        stats[f"badge {b['file']} placed"] = (f"{len(lod0)} LOD0 faces, kept {u0:.2f}-{u1:.2f} of its width, x{scale:.2f} to "
                                             f"{b['width']} m at {b['centre']} on {mid}; {n_out} faces over its levels")


EXT_RAISED_LEVELS = "01"         # the levels a raised badge (another car's LOD0 letters) is drawn at


def _ext_panel_edits(spec, P, K, piece, kinds, lvl, stats, lens_ref=None, graft_ref=None):
    """The other model's panels adjusted before use (source car space, each level), pieces chosen by their centre's box:
    registry "piece_scale" [{"box": [x0, y0, z0, x1, y1, z1], "scale": [sx, sy, sz]}]: the piece scaled about its centre
    (a door or bonnet a few mm larger, its shut lines narrower); "seam_ring" [{"box": [...], "kind": kind, "width": m,
    "lift": m, "ao": a}]: a ribbon of that kind round the piece's open edge, laid outwards on the panel it sits on (a fuel flap
    modelled flush over the panel, its shut line only in the other model's textures), with "ao" its corners' ambient term at
    most a (a paint ribbon shaded as a shut line, not a black outline).  Returns P, K, piece and each face's AO cap (NaN:
    none)."""
    import numpy as np
    c = P.mean(1)
    out_P, out_K, out_piece = [P], [K], [piece]
    out_ao = [np.full(len(P), np.nan)]

    def pieces_in(box):
        lo, hi = np.array(box[:3]), np.array(box[3:])
        got = []
        for pid in np.unique(piece):
            m = piece == pid
            cc = c[m].mean(0)
            if (cc >= lo).all() and (cc <= hi).all():
                got.append(pid)
        return got
    for e in spec.get("piece_scale", ()):
        s = np.array(e["scale"], float)
        for pid in pieces_in(e["box"]):
            m = piece == pid
            cc = P[m].reshape(-1, 3).mean(0)
            P[m] = cc + (P[m] - cc) * s
            stats[f"piece scaled (LOD{lvl})"] += int(m.sum())
    for e in spec.get("seam_ring", ()):
        if e["kind"] not in kinds:
            raise ConvError(f"registry exterior_replace seam_ring: no kind {e['kind']}")
        ki = kinds.index(e["kind"])
        for pid in pieces_in(e["box"]):
            m = np.nonzero(piece == pid)[0]
            key = lambda p: tuple(np.round(p * 1e4).astype(int))
            edges = defaultdict(list)
            for f in m:
                for a, b in ((0, 1), (1, 2), (2, 0)):
                    edges[(min(key(P[f][a]), key(P[f][b])), max(key(P[f][a]), key(P[f][b])))].append((f, a, b))
            cq = P[m].reshape(-1, 3).mean(0)
            # the open edges chained into loops; the ring goes round the outermost (a flap's skin edge, not its return)
            nxt, fnorm = {}, {}
            for (ka, kb), uses in edges.items():
                if len(uses) == 1:
                    f, a, b = uses[0]
                    k1, k2 = key(P[f][a]), key(P[f][b])
                    nxt[k1] = k2
                    fv = np.cross(P[f][1] - P[f][0], P[f][2] - P[f][0])
                    fnorm[k1] = fv / (np.linalg.norm(fv) + 1e-15)
            loops, seen_k = [], set()
            for k0 in list(nxt):
                if k0 in seen_k:
                    continue
                loop, k = [], k0
                while k in nxt and k not in seen_k:
                    seen_k.add(k)
                    loop.append(k)
                    k = nxt[k]
                if len(loop) >= 3:
                    loops.append(loop)
            ring = []
            if loops:
                loop = max(loops, key=lambda lp: np.mean([np.linalg.norm(np.array(q) / 1e4 - cq) for q in lp]))
                pts = np.array([np.array(q) / 1e4 for q in loop])
                nrm = np.array([fnorm[q] for q in loop])
                n_ = len(pts)
                outv = []
                for i in range(n_):
                    t = pts[(i + 1) % n_] - pts[i - 1]
                    o = np.cross(t, nrm[i])
                    o /= np.linalg.norm(o) + 1e-15
                    if np.dot(o, pts[i] - cq) < 0:
                        o = -o
                    outv.append(o)
                outv = np.array(outv)
                q_in = pts + nrm * e.get("lift", 0.0004)
                q_out = q_in + outv * e["width"]
                for i in range(n_):
                    j = (i + 1) % n_
                    for tri in ((q_in[i], q_out[j], q_in[j]), (q_in[i], q_out[i], q_out[j])):
                        tn = np.cross(tri[1] - tri[0], tri[2] - tri[0])
                        ring.append(tri if np.dot(tn, nrm[i]) >= 0 else (tri[0], tri[2], tri[1]))
            if ring:
                out_P.append(np.array(ring))
                out_K.append(np.full(len(ring), ki, dtype=K.dtype))
                out_piece.append(np.full(len(ring), pid, dtype=piece.dtype))
                out_ao.append(np.full(len(ring), float(e["ao"]) if "ao" in e else np.nan))
                stats[f"seam ring (LOD{lvl})"] += len(ring)
    P2, K2, piece2 = np.concatenate(out_P), np.concatenate(out_K), np.concatenate(out_piece)
    ao2 = np.concatenate(out_ao)
    for e in spec.get("lining_as", ()):
        K3 = _ext_lining_as(P2, K2, kinds, e, lvl, stats)
        if "ao" in e:
            # the lining's faces dressed as paint shaded as a shut line (their AO capped): a channel with a flat bottom
            # read as two dark lines with a lit strip between, a seam several times the gap's width
            ao2[(K3 != K2) & np.isnan(ao2)] = float(e["ao"])
        K2 = K3
    for e in spec.get("v_groove", ()):
        P2 = _ext_v_groove(P2, K2, kinds, e, lvl, stats)
    for e in spec.get("groove_ao", ()):
        m = _ext_groove(P2, K2, kinds, e) & np.isnan(ao2)
        ao2[m] = float(e["ao"])
        stats[f"shut-line groove faces shaded (LOD{lvl})"] += int(m.sum())
    if lvl == 0:
        for e in spec.get("vertex_moves", ()):
            P2 = _ext_vertex_moves(P2, e, stats)
    if graft_ref and lvl == 0:
        P2, K2, piece2, ao2 = _ext_graft(P2, K2, piece2, ao2, kinds, graft_ref, stats)
    if lens_ref is not None:
        P2, K2, piece2, ao2 = _ext_lens_layout(spec["lens_layout"], lens_ref, P2, K2, piece2, ao2, kinds, lvl, stats)
    return P2, K2, piece2, ao2


def _ext_vertex_moves(P, e, stats):
    """Registry exterior_replace "vertex_moves" [{"name", "moves": [{"from": [x, y, z], "to": [x, y, z]}], "mirror": true}]
    (LOD0, the other model's faces, source car space; mirror: the same moves on the other side, x negated):
    single vertices moved, every triangle corner at a "from" position (within 0.05 mm) to its "to" - the mesh
    stays closed. For small, measured fixes of a line's fairness (three vertices of its inboard row raised up
    to 5 mm, so it runs on into the lip's top row without a kink); an unmatched "from" stops the build."""
    import numpy as np
    flat = P.reshape(-1, 3).copy()
    biggest, n = 0.0, 0
    for sg in ((1.0, -1.0) if e.get("mirror") else (1.0,)):
        for m in e["moves"]:
            a = np.array([sg * m["from"][0], m["from"][1], m["from"][2]])
            b = np.array([sg * m["to"][0], m["to"][1], m["to"][2]])
            hit = np.linalg.norm(flat - a, axis=1) < 5e-5
            if not hit.any():
                raise ConvError(f"registry exterior_replace vertex_moves {e.get('name', '')}: no vertex at {list(a)}")
            flat[hit] = b
            n += 1
            biggest = max(biggest, float(np.linalg.norm(b - a)))
    stats[f"vertex_moves {e.get('name', '')}".rstrip() + " (LOD0)"] = f"{n} vertices moved, largest {biggest * 1000:.1f} mm"
    return flat.reshape(P.shape)


def _ext_lens_ref(src, cfg, file_maps=None):
    """(face centres, is-clear) of another FM2023 car's tail-lamp lenses in this car's space - registry exterior_replace
    "lens_layout" {"source": that car's zip name, "files": {its lens file: its lamp file, which parts_from maps (matrix,
    warp)}, "clear": [its clear lens materials], "red": [its red ones], "kinds": {"clear": kind, "red": kind}, "splits": n}:
    a port's lenses given a donor car's clear strip and red, so a donor car's lamp insides show through it."""
    import numpy as np
    maps = {k.lower(): v for e in src.parts_from for k, v in e["files"].items() if isinstance(v, dict)}
    # the source car's own lamps (exterior_replace file_maps): its own zip
    own = cfg["source"].lower() == Path(src.zip).stem.lower()
    if own:
        maps = {k.lower(): v for k, v in (file_maps or {}).items()}
    clear_m = {n.lower() for n in cfg["clear"]}
    red_m = {n.lower() for n in cfg["red"]}
    want = {k.lower(): v.lower() for k, v in cfg["files"].items()}
    pts, clear = [], []
    tris, tri_clear = [], []           # (boundary) the mapped lens faces, for the red / clear seam
    for rel, data in modelbin.entries(str(src.zip) if own else EXTRA_CAR_ZIPS[cfg["source"].lower()], ("*.modelbin",)):
        base = rel.lower().rsplit("/", 1)[-1][:-len(".modelbin")]
        if "__slod" in rel.lower() or base not in want:
            continue
        mp = maps[want[base]]
        M = mp["matrix"]
        md = modelbin.Model(data)
        for m in md.meshes:
            name = (md.materials.get(m["material"]) or "").lower()
            if "0" not in m["levels"] or name not in clear_m | red_m:
                continue
            for tri in md.triangles(m):
                # a few points a face (its centre, corners pulled in, edge middles): which kind lies where, away from
                # the seam (cfg "boundary": "clip" cuts along the seam itself: _ext_lens_seam)
                ws = ((1 / 3, 1 / 3, 1 / 3),) if not cfg.get("boundary") else \
                    ((1 / 3, 1 / 3, 1 / 3), (0.8, 0.1, 0.1), (0.1, 0.8, 0.1), (0.1, 0.1, 0.8),
                     (0.45, 0.45, 0.1), (0.1, 0.45, 0.45), (0.45, 0.1, 0.45))
                for w in ws:
                    c = [sum(w[i] * tri[i][k] for i in range(3)) for k in range(3)]
                    q = tuple(M[k][0] * c[0] + M[k][1] * c[1] + M[k][2] * c[2] + M[k][3] for k in range(3))
                    if mp.get("warp"):
                        q = warp_point(q, mp["warp"])
                    pts.append(q)
                    clear.append(name in clear_m)
                if cfg.get("boundary"):
                    tq = [tuple(M[k][0] * c[0] + M[k][1] * c[1] + M[k][2] * c[2] + M[k][3] for k in range(3)) for c in tri]
                    tris.append([warp_point(q, mp["warp"]) for q in tq] if mp.get("warp") else tq)
                    tri_clear.append(name in clear_m)
    if not pts:
        raise ConvError("registry exterior_replace lens_layout: no lens faces found")
    if cfg.get("boundary"):
        return np.array(pts), np.array(clear), _ext_lens_seam(np.array(tris), np.array(tri_clear))
    return np.array(pts), np.array(clear)


def _ext_lens_seam(T, is_clear):
    """The red / clear seam of a lens mesh (T: faces Nx3x3, is_clear per face) as segments: the edges one clear and one
    red face share (welded by position, 0.01 mm).  Returns (A, B, perp, n, pseudo_a, pseudo_b): each segment's ends, its
    unit direction across the seam into the clear side within the lens surface, the clear face's normal, and at each end
    the sum of the perps of the segments meeting there (a polyline's corner: the side of a point nearest the corner)."""
    import numpy as np
    from collections import defaultdict
    key = lambda p: tuple(int(round(c * 1e5)) for c in p)  # noqa: E731
    edges = defaultdict(list)
    for f, t in enumerate(T):
        for a, b in ((0, 1), (1, 2), (2, 0)):
            edges[tuple(sorted((key(t[a]), key(t[b]))))].append((f, a, b))
    A, B, PP, NN = [], [], [], []
    for e, uses in edges.items():
        cl = [u for u in uses if is_clear[u[0]]]
        rd = [u for u in uses if not is_clear[u[0]]]
        if not (cl and rd):
            continue
        f, a, b = cl[0]
        pa, pb = T[f][a], T[f][b]
        n = np.cross(T[f][1] - T[f][0], T[f][2] - T[f][0])
        if np.linalg.norm(n) < 1e-12 or np.linalg.norm(pb - pa) < 1e-7:
            continue
        n /= np.linalg.norm(n)
        perp = np.cross(n, pb - pa)
        perp /= np.linalg.norm(perp)
        third = T[f][3 - a - b]
        if np.dot(perp, third - pa) < 0:
            perp = -perp
        A.append(pa); B.append(pb); PP.append(perp); NN.append(n)
    if not A:
        raise ConvError("registry exterior_replace lens_layout: the source lens has no red / clear seam")
    A, B, PP, NN = map(np.array, (A, B, PP, NN))
    corner = defaultdict(lambda: np.zeros(3))
    for i in range(len(A)):
        corner[key(A[i])] += PP[i]
        corner[key(B[i])] += PP[i]
    return A, B, PP, NN, np.array([corner[key(p)] for p in A]), np.array([corner[key(p)] for p in B])


def _ext_graft_ref(src, entries):
    """The source's own faces for registry exterior_replace "recess_graft" (see _ext_graft), read from its zip (raw: the
    source's car space, before any fit): per entry its door faces of the listed materials in "box", its skin faces in
    "fit_box" (the rigid fit's reference), its ring material's points and its handle file's faces."""
    import numpy as np
    files = {f.lower() for e in entries for f in (e["door"], e["handle"])}
    got = defaultdict(list)
    for rel, data in modelbin.entries(str(src.zip), ("*.modelbin",)):
        base = rel.lower().rsplit("/", 1)[-1][:-len(".modelbin")]
        if "__slod" in rel.lower() or base not in files:
            continue
        md = modelbin.Model(data)
        for m in md.meshes:
            if "0" not in m["levels"] or modelbin.KIT.search(m["name"]) or "damage_" in m["name"].lower():
                continue
            name = (md.materials.get(m["material"]) or "").lower()
            got[base] += [(np.array(t, float), name) for t in md.triangles(m)]
    out = []
    for e in entries:
        def inside(t, b):
            c = t.mean(0)
            return all(b[k] <= c[k] <= b[k + 3] for k in range(3))
        mats = {k.lower(): v for k, v in e["materials"].items()}
        door = [(t, mats[n]) for t, n in got[e["door"].lower()] if n in mats and inside(t, e["box"])]
        ring = [t for t, n in got[e["door"].lower()] if n == e["ring"].lower() and inside(t, e["box"])]
        skin = [t for t, n in got[e["door"].lower()] if n == e["skin"].lower() and inside(t, e["fit_box"])]
        handle = [(t, e.get("handle_kind", "paint")) for t, n in got[e["handle"].lower()]]
        if not (door and ring and skin and handle):
            raise ConvError(f"registry exterior_replace recess_graft: {e['door']} / {e['handle']}: faces missing "
                            f"(door {len(door)}, ring {len(ring)}, skin {len(skin)}, handle {len(handle)})")
        # the ring's outline from points along its faces' edges (its corners alone leave gaps between angles)
        R3 = np.array(ring)
        w = np.linspace(0.0, 1.0, 9)[:, None, None]
        pts = np.concatenate([R3[:, i] + w * (R3[:, (i + 1) % 3] - R3[:, i]) for i in range(3)]).reshape(-1, 3)
        out.append({"e": e, "door": door, "ring": pts, "skin": np.array(skin), "handle": handle})
    return out


def _ext_graft(P, K, piece, ao, kinds, gref, stats):
    """Registry exterior_replace "recess_graft" [{"door": source door file, "handle": its handle file, "materials": {door
    material: kind} (the recess's skin and its ring), "skin": the door's paint material, "ring": the ring's material,
    "box": the recess's box, "fit_box": the skin round it, "margin_mm", "strip_mm", "reach_mm"}] (LOD0, source car space):
    the other model's door-handle recess replaced by the source's own - its bowl, ring and handle as they are, placed by a
    rigid fit to the other model's door (its offset along the door's normal and two tilts; no sliding, no bending).
    Outlines in the door's plane, as radius by angle round the ring's centre: the source's recess cut along O, its ring
    plus margin_mm; the other model's door cut along O2, O plus strip_mm or its own recess plus 1.5 mm, whichever is wider
    (its faces inside O2 within a few cm of the door, its recess and handle, left out); the two cut edges joined by a strip
    of new paint faces sharing their corners (shaded with the door by the normals that follow).  A port: the
    the port's coarse recess and handle, the source's in their place."""
    import numpy as np
    NB = 360
    kp = kinds.index("paint")
    for g in gref:                     # a kind of the source's own (its ring's rubber: a class of the registry's)
        for k in {k for _, k in g["door"] + g["handle"]} - set(kinds):
            kinds.append(k)
    conv_P, conv_K, conv_pc, conv_ao = [P], [K], [piece], [ao]
    next_piece = int(piece.max()) + 1 if len(piece) else 0
    for g in gref:
        e = g["e"]
        ring = g["ring"]
        c0 = ring.mean(0)
        _, _, Vt = np.linalg.svd(ring - c0)
        n0, u0 = Vt[2], Vt[0]
        if n0[0] * c0[0] < 0:
            n0 = -n0                                   # outward: away from the car's centre line
        v0 = np.cross(n0, u0)

        def polar(Q, c, u, v):
            d = Q - c
            a, b = d @ u, d @ v
            return np.hypot(a, b), np.arctan2(b, a)

        def outline(r, th, fn=np.maximum):
            bins = ((th + np.pi) / (2 * np.pi) * NB).astype(int) % NB
            o = np.full(NB, np.nan)
            for bi, rv in zip(bins, r):
                o[bi] = rv if np.isnan(o[bi]) else fn(o[bi], rv)
            ok = ~np.isnan(o)
            if ok.sum() < NB // 4:
                raise ConvError(f"registry exterior_replace recess_graft {e['door']}: no closed outline")
            idx = np.arange(NB)
            o = np.interp(idx, np.r_[idx[ok] - NB, idx[ok], idx[ok] + NB], np.r_[o[ok], o[ok], o[ok]])
            return o

        def smooth(o, w):
            ext = np.r_[o[-w:], o, o[:w]]
            mx = np.array([ext[i:i + 2 * w + 1].max() for i in range(NB)])
            ext = np.r_[mx[-w:], mx, mx[:w]]
            return np.array([ext[i:i + 2 * w + 1].mean() for i in range(NB)])

        def at(o, th):
            x = (th + np.pi) / (2 * np.pi) * NB - 0.5
            i0 = np.floor(x).astype(int)
            f = x - i0
            return o[i0 % NB] * (1 - f) + o[(i0 + 1) % NB] * f
        rr, tt = polar(ring, c0, u0, v0)
        r_O = smooth(outline(rr, tt), 2) + e.get("margin_mm", 1.0) / 1000
        # the rigid fit: the skin round the recess (O + 4 mm .. O + reach) onto the other model's paint, point to plane;
        # unknowns the offset along n0 and the tilts about u0 and v0 (about the ring's centre)
        S = np.unique(np.round(np.concatenate([g["skin"].mean(1), g["skin"].reshape(-1, 3)]), 7), axis=0)
        rs_, ts_ = polar(S, c0, u0, v0)
        S = S[(rs_ > at(r_O, ts_) + 0.004) & (rs_ < at(r_O, ts_) + e.get("reach_mm", 30) / 1000)]
        paint = K == kp
        cP = P.mean(1)
        rp, tp = polar(cP, c0, u0, v0)
        dn = (cP - c0) @ n0
        tgt = paint & (rp < at(r_O, tp) + 0.08) & (np.abs(dn) < 0.06)
        TA, TB, TC = P[tgt, 0], P[tgt, 1], P[tgt, 2]
        TN = np.cross(TB - TA, TC - TA)
        TN /= np.linalg.norm(TN, axis=1)[:, None] + 1e-15
        R, t = np.eye(3), np.zeros(3)
        for _ in range(12):
            X = (S - c0) @ R.T + c0 + t
            nq = len(X)
            Q, _w = _ext_closest(np.repeat(X, len(TA), 0), np.tile(TA, (nq, 1)), np.tile(TB, (nq, 1)),
                                 np.tile(TC, (nq, 1)))
            dd = np.linalg.norm(Q - np.repeat(X, len(TA), 0), axis=1).reshape(nq, len(TA))
            j = dd.argmin(1)
            Qj = Q.reshape(nq, len(TA), 3)[np.arange(nq), j]
            Nj = TN[j] * np.sign((TN[j] @ n0))[:, None]
            ok = dd[np.arange(nq), j] < 0.008
            Xc = X - (c0 + t)
            J = np.c_[Nj @ n0, (np.cross(u0, Xc) * Nj).sum(1), (np.cross(v0, Xc) * Nj).sum(1)][ok]
            res = -((X - Qj) * Nj).sum(1)[ok]
            x = np.linalg.lstsq(J, res, rcond=None)[0]
            w_ = x[1] * u0 + x[2] * v0
            ang = np.linalg.norm(w_)
            if ang > 1e-12:
                kx = w_ / ang
                Kx = np.array([[0, -kx[2], kx[1]], [kx[2], 0, -kx[0]], [-kx[1], kx[0], 0]])
                dR = np.eye(3) + math.sin(ang) * Kx + (1 - math.cos(ang)) * Kx @ Kx
            else:
                dR = np.eye(3)
            R = dR @ R
            t = t + x[0] * n0
        X = (S - c0) @ R.T + c0 + t
        nq = len(X)
        Q, _w = _ext_closest(np.repeat(X, len(TA), 0), np.tile(TA, (nq, 1)), np.tile(TB, (nq, 1)), np.tile(TC, (nq, 1)))
        dd = np.linalg.norm(Q - np.repeat(X, len(TA), 0), axis=1).reshape(nq, len(TA)).min(1)
        tilt = math.degrees(math.acos(max(-1.0, min(1.0, (R @ n0) @ n0))))
        stats[f"recess graft {e['door']}: fit"] = (f"offset {(t @ n0) * 1000:.1f} mm along the door's normal, tilt "
                                                   f"{tilt:.2f} deg; skin to door median {np.median(dd) * 1000:.2f} mm, "
                                                   f"90 % {np.percentile(dd, 90) * 1000:.2f}")

        def place(T3):
            return (T3 - c0) @ R.T + c0 + t
        c1, n1, u1, v1 = c0 + t, R @ n0, R @ u0, R @ v0
        # the door's surface over the recess: a quadric in the plane's coordinates through the placed skin samples
        a_, b_ = (X - c1) @ u1, (X - c1) @ v1
        h_ = (X - c1) @ n1
        Aq = np.c_[np.ones(len(a_)), a_, b_, a_ * a_, b_ * b_, a_ * b_]
        qc = np.linalg.lstsq(Aq, h_, rcond=None)[0]

        def depth(Q3):
            d = Q3 - c1
            a, b = d @ u1, d @ v1
            return d @ n1 - np.c_[np.ones(len(a)), a, b, a * a, b * b, a * b] @ qc
        # the other model's recess and handle: its paint faces near O off the door's surface by over 1.5 mm
        V3 = P.reshape(-1, 3)
        rv, tv = polar(V3, c1, u1, v1)
        dv = depth(V3)
        near = (rv < at(r_O, tv) + e.get("reach_mm", 30) / 1000 * 0.8) & (np.abs(dv) < 0.06)
        off = near & (np.abs(dv) > 0.0015) & np.repeat(paint, 3)
        r_own = outline(rv[off], tv[off]) if off.sum() > 20 else np.zeros(NB)
        r_O2 = smooth(np.maximum(r_O + e.get("strip_mm", 3.0) / 1000, r_own + 0.0015), 3)
        stats[f"recess graft {e['door']}: outlines"] = (
            f"O {r_O.min() * 1000:.0f}..{r_O.max() * 1000:.0f} mm, the strip {(r_O2 - r_O).min() * 1000:.1f}.."
            f"{(r_O2 - r_O).max() * 1000:.1f} mm wide")

        def cut(F, s, keep_pos):
            """Faces F (n, 3, 3) cut where s (n, 3) changes sign, keeping s >= 0 (keep_pos) or s <= 0; the cut points
            computed from each edge's ends in a fixed order (a neighbour's cut lands on the same point).  Returns the kept
            faces, the face index each came from and the cut segments (ordered with the kept side's winding)."""
            s = np.where(s == 0, 1e-12, s) * (1.0 if keep_pos else -1.0)
            outF, src_i, segs = [], [], []
            for f in range(len(F)):
                s3 = s[f]
                if (s3 > 0).all():
                    outF.append(F[f]); src_i.append(f)
                    continue
                if (s3 < 0).all():
                    continue
                poly, new = [], []
                for i in range(3):
                    j = (i + 1) % 3
                    if s3[i] > 0:
                        poly.append(F[f][i])
                    if (s3[i] > 0) != (s3[j] > 0):
                        a, b, sa, sb = F[f][i], F[f][j], s3[i], s3[j]
                        if tuple(b) < tuple(a):
                            a, b, sa, sb = b, a, sb, sa
                        q = a + (sa / (sa - sb)) * (b - a)
                        poly.append(q)
                        new.append(len(poly) - 1)
                for i in range(1, len(poly) - 1):
                    outF.append(np.array([poly[0], poly[i], poly[i + 1]])); src_i.append(f)
                # the cut edge: between the two new points, consecutive (or last-first) in the polygon
                i0, i1 = new
                segs.append((poly[i0], poly[i1]) if i1 == i0 + 1 else (poly[i1], poly[i0]))
            return np.array(outF).reshape(-1, 3, 3), np.array(src_i, int), segs
        # the other model: faces in the window round the door, cut along O2 (outside kept), inside left out
        win = (np.abs(depth(cP)) < 0.05) & (rp < at(r_O, tp) + 0.1)
        sO2 = (rv - at(r_O2, tv)).reshape(-1, 3)
        Fw, iw, seg_out = cut(P[win], sO2[win], True)
        stats[f"recess graft {e['door']}: the other model's faces"] = (
            f"{int(win.sum())} in the window, {int((sO2[win] < 0).all(1).sum())} inside left out, "
            f"{len(seg_out)} cut")
        rest = ~win
        conv_P[0], conv_K[0], conv_pc[0], conv_ao[0] = (
            np.concatenate([conv_P[0][rest], Fw]), np.concatenate([conv_K[0][rest], K[win][iw]]),
            np.concatenate([conv_pc[0][rest], piece[win][iw]]), np.concatenate([conv_ao[0][rest], ao[win][iw]]))
        P, K, piece, ao = conv_P[0], conv_K[0], conv_pc[0], conv_ao[0]
        cP = P.mean(1)
        rp, tp = polar(cP, c1, u1, v1)
        paint = K == kp
        # the source: its recess faces placed, cut along O (inside kept), its handle whole
        D = place(np.array([t3 for t3, _ in g["door"]]))
        Dk = np.array([kinds.index(k) for _, k in g["door"]], dtype=K.dtype)
        shallow = np.abs(depth(D.mean(1))) < 0.05          # not the door's inner side behind the recess
        D, Dk = D[shallow], Dk[shallow]
        rd, td = polar(D.reshape(-1, 3), c1, u1, v1)
        Fd, idd, seg_in = cut(D, (rd - at(r_O, td)).reshape(-1, 3), False)
        Hh = place(np.array([t3 for t3, _ in g["handle"]]))
        Hk = np.array([kinds.index(k) for _, k in g["handle"]], dtype=K.dtype)
        rh, th = polar(Hh.reshape(-1, 3), c1, u1, v1)
        if (rh > at(r_O2, th)).any():
            raise ConvError(f"registry exterior_replace recess_graft {e['handle']}: the handle reaches past the cut")

        def chain(segs):
            key = lambda p: tuple(np.round(p, 8))  # noqa: E731
            nxt = {}
            for a, b in segs:
                nxt[key(a)] = (key(b), b)
            start = next(iter(nxt))
            loop, k, guard = [], start, 0
            while True:
                kb, pb = nxt[k]
                loop.append(pb)
                k = kb
                guard += 1
                if k == start or guard > len(segs) + 1:
                    break
                if k not in nxt:
                    raise ConvError(f"registry exterior_replace recess_graft {e['door']}: an open cut edge")
            if len(loop) != len(segs):
                raise ConvError(f"registry exterior_replace recess_graft {e['door']}: the cut edge is {len(segs)} "
                                f"segments in more than one loop ({len(loop)} in the first)")
            return np.array(loop)
        Li, Lo = chain(seg_in), chain(seg_out)

        def ordered(L):
            _, th_ = polar(L, c1, u1, v1)
            if np.sum(np.diff(np.unwrap(th_))) < 0:
                L, th_ = L[::-1], th_[::-1]
            k = int(np.argmin(th_))
            L, th_ = np.roll(L, -k, 0), np.unwrap(np.roll(th_, -k))
            if (np.diff(th_) < -1e-9).any():
                raise ConvError(f"registry exterior_replace recess_graft {e['door']}: a cut edge turns back")
            return L, th_
        (Li, ti), (Lo, to) = ordered(Li), ordered(Lo)
        ti, to = ti - ti[0], to - ti[0]                      # both from the inner loop's first angle
        to = np.where(to < 0, to + 2 * np.pi, to)
        k = int(np.argmin(to))
        Lo, to = np.roll(Lo, -k, 0), np.roll(to, -k)
        strip = []
        i = j = 0
        ni, no = len(Li), len(Lo)
        while i < ni or j < no:
            ti_n = ti[i + 1] if i + 1 < ni else 2 * np.pi + ti[0]
            to_n = to[j + 1] if j + 1 < no else 2 * np.pi + to[0]
            if (i < ni and ti_n <= to_n) or j >= no:
                strip.append((Li[i % ni], Li[(i + 1) % ni], Lo[j % no])); i += 1
            else:
                strip.append((Li[i % ni], Lo[(j + 1) % no], Lo[j % no])); j += 1
        S3 = np.array(strip)
        # winding as the other model's door faces round it (their normals' side of n1)
        ref_ = paint & (rp > at(r_O2, tp)) & (rp < at(r_O2, tp) + 0.02) & (np.abs(depth(cP)) < 0.01)
        RN = np.cross(P[ref_, 1] - P[ref_, 0], P[ref_, 2] - P[ref_, 0])
        side = np.sign(np.median(RN @ n1)) if len(RN) else 1.0
        SN = np.cross(S3[:, 1] - S3[:, 0], S3[:, 2] - S3[:, 0])
        flip = (SN @ n1) * side < 0
        S3[flip] = S3[flip][:, [0, 2, 1]]
        DN = np.cross(Fd[:, 1] - Fd[:, 0], Fd[:, 2] - Fd[:, 0])
        outer = np.abs(depth(Fd.mean(1))) < 0.002
        if outer.any() and np.median(DN[outer] @ n1) * side < 0:
            Fd, Hh = Fd[:, [0, 2, 1]], Hh[:, [0, 2, 1]]
        good = np.linalg.norm(np.cross(S3[:, 1] - S3[:, 0], S3[:, 2] - S3[:, 0]), axis=1) > 1e-12
        S3 = S3[good]
        stats[f"recess graft {e['door']}: placed"] = (f"{len(Fd)} recess faces, {len(Hh)} handle faces, a strip of "
                                                      f"{len(S3)} faces ({len(Li)} / {len(Lo)} edge points)")
        add_P = [Fd, Hh, S3]
        add_K = [Dk[idd], Hk, np.full(len(S3), kp, dtype=K.dtype)]
        add_pc = [np.full(len(Fd), next_piece), np.full(len(Hh), next_piece + 1), np.full(len(S3), next_piece + 2)]
        next_piece += 3
        P = np.concatenate([P] + add_P)
        K = np.concatenate([K] + add_K)
        piece = np.concatenate([piece] + [a.astype(piece.dtype) for a in add_pc])
        ao = np.concatenate([ao, np.full(len(Fd) + len(Hh) + len(S3), np.nan)])
        conv_P, conv_K, conv_pc, conv_ao = [P], [K], [piece], [ao]
    return P, K, piece, ao


def _ext_close_t_junctions(F, pc, aa, sv, side):
    """Faces next to faces split further (the lens seam's own splits) re-made without T-junctions: a face whose edge
    carries another face's corner (an edge middle, or a middle of a middle) is fanned from its centre over every point on
    its outline, so no crack can open along the shared edge.  Returns F, pieces, AO caps and corner sides (side(faces))."""
    import numpy as np
    V = {tuple(p) for p in F.reshape(-1, 3).tolist()}

    def on(a, b, depth=4):
        m = (a + b) / 2
        if depth == 0 or tuple(m.tolist()) not in V:
            return []
        return on(a, m, depth - 1) + [m] + on(m, b, depth - 1)
    keep, newF, newP, newA = [], [], [], []
    for f in range(len(F)):
        ring = []
        for i in range(3):
            a, b = F[f][i], F[f][(i + 1) % 3]
            ring.append(a)
            ring += on(a, b)
        if len(ring) == 3:
            keep.append(f)
            continue
        c = F[f].mean(0)
        for i in range(len(ring)):
            newF.append(np.array([c, ring[i], ring[(i + 1) % len(ring)]]))
            newP.append(pc[f]); newA.append(aa[f])
    if not newF:
        return F, pc, aa, sv
    keep = np.array(keep, int)
    G = np.array(newF)
    return (np.concatenate([F[keep], G]), np.concatenate([pc[keep], np.array(newP, dtype=pc.dtype)]),
            np.concatenate([aa[keep], np.array(newA, dtype=aa.dtype)]), np.concatenate([sv[keep], side(G)]))


def _ext_lens_side(C, ref, near_mm=12.0):
    """Each point's signed distance to the source lens's red / clear seam across the lens surface (> 0: clear): its
    distance to the nearest seam segment with the part along the lens's normal left out (the two lenses lie a few mm apart
    in depth), its sign from that segment's side (at a segment's end, its corner's).  Points over near_mm from the seam take
    their side from the nearest of the lens's own points instead (a seam on the far side of the lens's curve misleads)."""
    import numpy as np
    pts, clear, (A, B, PP, NN, PA, PB) = ref
    D = B - A
    L2 = (D ** 2).sum(1)
    out = np.empty(len(C))
    for s in range(0, len(C), 512):
        Q = C[s:s + 512]
        t = np.clip((((Q[:, None, :] - A[None]) * D[None]).sum(2)) / L2[None], 0.0, 1.0)
        V = Q[:, None, :] - (A[None] + t[..., None] * D[None])
        V = V - (V * NN[None]).sum(2)[..., None] * NN[None]
        d = np.sqrt((V ** 2).sum(2))
        j = d.argmin(1)
        r = np.arange(len(Q))
        tj, vj = t[r, j], V[r, j]
        side = np.where(tj <= 0.0, (vj * PA[j]).sum(1), np.where(tj >= 1.0, (vj * PB[j]).sum(1), (vj * PP[j]).sum(1)))
        dist = d[r, j]
        far = dist > near_mm / 1000
        if far.any():
            k = ((Q[far][:, None, :] - pts[None]) ** 2).sum(2).argmin(1)
            side[far] = np.where(clear[k], 1.0, -1.0)
        out[s:s + 512] = np.where(side >= 0, dist, -dist)
    return out


def _ext_lens_layout(cfg, ref, P, K, piece, ao, kinds, lvl, stats):
    """Registry exterior_replace "lens_layout" (see exterior_replace): the other model's lens faces (cfg["kinds"]: clear /
    red) take another FM2023 car's clear and red layout - each face (at LOD0 cut cfg["splits"] times in four) the kind
    of the nearest face of that car's lens, mapped into this car's space as its lamp is (ref: points, is-clear)."""
    import numpy as np
    kc, kr = kinds.index(cfg["kinds"]["clear"]), kinds.index(cfg["kinds"]["red"])
    sel = np.isin(K, [kc, kr])
    if not sel.any():
        return P, K, piece, ao
    pts, clear = ref[:2]
    keepP, keepK, keepPc, keepA = [P[~sel]], [K[~sel]], [piece[~sel]], [ao[~sel]]
    F, pc, aa = P[sel], piece[sel], ao[sel]
    for _ in range(int(cfg.get("splits", 3)) if lvl == 0 else 0):
        a, b, c = F[:, 0], F[:, 1], F[:, 2]
        ab, bc, ca = (a + b) / 2, (b + c) / 2, (c + a) / 2
        F = np.concatenate([np.stack(q, 1) for q in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))])
        pc, aa = np.tile(pc, 4), np.tile(aa, 4)
    if cfg.get("boundary") == "clip":
        # each corner's side: its signed distance across the lens to the source lens's own red / clear seam (> 0: clear;
        # _ext_lens_side); the faces across the seam split further (cfg "seam_splits" times, at LOD0), then cut along
        # it (where that distance is 0, linear on each edge): the seam's own line, no per-face or per-point steps
        def side(F_):
            return _ext_lens_side(F_.reshape(-1, 3), ref).reshape(-1, 3)
        sv = side(F)
        for _ in range(int(cfg.get("seam_splits", 2)) if lvl == 0 else 0):
            st = ~((sv >= 0).all(1) | (sv <= 0).all(1))
            if not st.any():
                break
            G, gp, ga = F[st], pc[st], aa[st]
            a, b, c = G[:, 0], G[:, 1], G[:, 2]
            ab, bc, ca = (a + b) / 2, (b + c) / 2, (c + a) / 2
            G = np.concatenate([np.stack(q, 1) for q in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))])
            F = np.concatenate([F[~st], G])
            pc, aa = np.concatenate([pc[~st], np.tile(gp, 4)]), np.concatenate([aa[~st], np.tile(ga, 4)])
            sv = np.concatenate([sv[~st], side(G)])
        F, pc, aa, sv = _ext_close_t_junctions(F, pc, aa, sv, side)
        outF, outK, outP, outA = [], [], [], []
        for f in range(len(F)):
            s3 = sv[f]
            if (s3 >= 0).all() or (s3 <= 0).all():
                outF.append(F[f]); outK.append(kc if s3.sum() >= 0 else kr); outP.append(pc[f]); outA.append(aa[f])
                continue
            for want, kk in ((1.0, kc), (-1.0, kr)):
                poly = []
                for i in range(3):
                    j = (i + 1) % 3
                    a_, b_ = s3[i] * want, s3[j] * want
                    if a_ >= 0:
                        poly.append(F[f][i])
                    if (a_ >= 0) != (b_ >= 0):
                        tt = a_ / (a_ - b_)
                        poly.append(F[f][i] + tt * (F[f][j] - F[f][i]))
                for i in range(1, len(poly) - 1):
                    outF.append(np.array([poly[0], poly[i], poly[i + 1]])); outK.append(kk); outP.append(pc[f])
                    outA.append(aa[f])
        F = np.array(outF)
        newK = np.array(outK, dtype=K.dtype)
        pc, aa = np.array(outP, dtype=pc.dtype), np.array(outA, dtype=aa.dtype)
        stats[f"lens layout clear / red faces (LOD{lvl})"] = (f"{int((newK == kc).sum())} / {int((newK == kr).sum())}, "
                                                             "cut along the boundary")
        return (np.concatenate(keepP + [F]), np.concatenate(keepK + [newK]), np.concatenate(keepPc + [pc]),
                np.concatenate(keepA + [aa]))
    cen = F.mean(1)
    near = np.empty(len(cen), int)
    for s in range(0, len(cen), 2048):
        near[s:s + 2048] = ((cen[s:s + 2048, None, :] - pts[None]) ** 2).sum(2).argmin(1)
    newK = np.where(clear[near], kc, kr).astype(K.dtype)
    stats[f"lens layout clear / red faces (LOD{lvl})"] = f"{int((newK == kc).sum())} / {int((newK == kr).sum())}"
    return (np.concatenate(keepP + [F]), np.concatenate(keepK + [newK]), np.concatenate(keepPc + [pc]),
            np.concatenate(keepA + [aa]))


def _ext_v_groove(P, K, kinds, e, lvl, stats):
    """Registry exterior_replace "v_groove" [{"name", "boxes": [[x0, y0, z0, x1, y1, z1]], "axis": [x, y, z] (the panels'
    outward normal), "mirror": true (x's sign from the side), "skin_mm": below the panels by more than this a vertex is the
    channel's (the panels' own small steps stay), "max_mm": deeper than this it is the lining behind (left), "radius_mm":
    the panels round a vertex (lateral)}]: a flat-floored shut-line channel made a V - every channel vertex moved across
    the line toward the floor's centre line by its depth's share of the floor's (the floor itself onto the line, a
    wall's top not at all). The panels' surface vertices never move (the door skin cannot stretch); the gap's width at
    the surface stays.  Returns P (a copy)."""
    import numpy as np
    kp = kinds.index("paint")
    c = P.mean(1)
    inbox = np.zeros(len(P), bool)
    for bx in e["boxes"]:
        inbox |= ((c >= np.array(bx[:3])) & (c <= np.array(bx[3:]))).all(1)
    fsel = np.nonzero(inbox & (K == kp))[0]
    P = P.copy()
    if not len(fsel):
        stats[f"v-groove {e['name']} (LOD{lvl})"] = "no faces"
        return P
    corners = P[fsel].reshape(-1, 3)
    keys = np.round(corners * 1e5).astype(np.int64)
    uk, inv = np.unique(keys, axis=0, return_inverse=True)
    inv = inv.reshape(-1)
    V = np.zeros((len(uk), 3))
    np.add.at(V, inv, corners)
    V /= np.bincount(inv, minlength=len(uk))[:, None]
    ax = np.tile(np.array(e["axis"], float), (len(V), 1))
    if e.get("mirror"):
        ax[:, 0] *= np.where(V[:, 0] < 0, -1.0, 1.0)
    ax /= np.linalg.norm(ax, axis=1)[:, None]
    skin, dmax, rad = e.get("skin_mm", 1.0) / 1000, e.get("max_mm", 6.0) / 1000, e.get("radius_mm", 12.0) / 1000
    fr = e.get("floor_radius_mm", 25.0) / 1000            # the floor's vertices round a channel vertex (a coarse model's are far apart)
    cell = max(rad, fr)
    grid = defaultdict(list)
    gk = np.floor(V / cell).astype(np.int64)
    for i, g in enumerate(map(tuple, gk)):
        grid[g].append(i)

    # "along": the seam's direction; neighbourhoods are ellipses, r across the line, ALONG along it (a coarse model's
    # shut-line faces run 5 cm along the seam, a few mm across)
    along = np.array(e.get("along", (0.0, 0.0, 0.0)), float)
    along = along / np.linalg.norm(along) if along.any() else None
    span = e.get("along_mm", 60.0) / 1000

    def near(i, r):
        g = gk[i]
        reach = int(np.ceil(span / cell)) if along is not None else 1
        rg = range(-reach, reach + 1)
        ids = [j for dx in rg for dy in rg for dz in rg for j in grid.get((g[0] + dx, g[1] + dy, g[2] + dz), ())]
        ids = np.array(ids)
        d = V[ids] - V[i]
        lat = d - np.outer(d @ ax[i], ax[i])
        if along is None:
            return ids[(lat ** 2).sum(1) < r * r]
        a = lat @ along
        acr = lat - np.outer(a, along)
        return ids[(acr ** 2).sum(1) / (r * r) + a * a / (span * span) < 1.0]
    h = (V * ax).sum(1)
    depth = np.zeros(len(V))
    for i in range(len(V)):
        nb = near(i, rad)
        depth[i] = (V[nb] @ ax[i]).max() - V[i] @ ax[i]
    vin = np.zeros(len(V), bool)
    for bx in e["boxes"]:
        vin |= ((V >= np.array(bx[:3])) & (V <= np.array(bx[3:]))).all(1)
    # the vertex itself in a box, not only its face's centre: a coarse face reaches 5 cm past its centre (the bonnet line's
    # last faces reached the headlamp corner)
    chan = (depth > skin) & (depth < dmax) & vin
    # each channel vertex's floor: the deepest channel vertices round it (within 10 mm), a floor its deepest quarter
    ci = np.nonzero(chan)[0]
    new = V.copy()
    moved = 0
    for i in ci:
        nb = near(i, 0.010 if along is not None else fr)
        nb = nb[chan[nb]]
        dl = depth[nb].max()
        if dl - skin < 0.0005:
            continue
        fl = nb[depth[nb] > skin + 0.75 * (dl - skin)]
        if len(fl) < 2:
            continue
        cen = V[fl].mean(0)
        Q = V[fl] - cen
        Q -= np.outer(Q @ ax[i], ax[i])
        if along is not None:                                      # along the seam: given (a coarse model's floor
            s = along - (along @ ax[i]) * ax[i]                    # pairs lie across it)
            s /= np.linalg.norm(s)
        else:
            s = np.linalg.svd(Q, full_matrices=False)[2][0]
        lat = np.cross(ax[i], s)
        lat /= np.linalg.norm(lat) + 1e-15
        off = (V[i] - cen) @ lat
        if abs(off) > e.get("max_offset_mm", 7.0) / 1000:
            continue                                    # not across this channel from its floor
        f = min(1.0, max(0.0, (depth[i] - skin) / (dl - skin)))
        new[i] = V[i] - lat * off * f
        moved += 1
    # a move that turns a face over (a coarse wall whose far corner lies across the line) is taken back, with every
    # other move of that face's corners, until none turns
    fi = inv.reshape(-1, 3)
    n0 = np.cross(V[fi[:, 1]] - V[fi[:, 0]], V[fi[:, 2]] - V[fi[:, 0]])
    undone = 0
    for _ in range(8):
        n1 = np.cross(new[fi[:, 1]] - new[fi[:, 0]], new[fi[:, 2]] - new[fi[:, 0]])
        bad = (n0 * n1).sum(1) <= 0
        bad &= np.linalg.norm(n0, axis=1) > 1e-12
        if not bad.any():
            break
        back = np.unique(fi[bad])
        undone += int((np.abs(new[back] - V[back]).max(1) > 0).sum())
        new[back] = V[back]
    moved -= undone
    # the skin is untouched by construction: check it
    assert np.abs(new[~chan] - V[~chan]).max(initial=0.0) == 0.0
    # every face's corner at a moved vertex follows it (the lining behind, faces outside the boxes): no cracks
    mv = np.nonzero(np.abs(new - V).max(1) > 0)[0]
    if len(mv):
        allk = np.round(P.reshape(-1, 3) * 1e5).astype(np.int64)
        mk = uk[mv]
        order = np.lexsort(mk.T[::-1])
        mk, mvo = mk[order], mv[order]
        flat = P.reshape(-1, 3)
        view = lambda a: np.ascontiguousarray(a).view([("", a.dtype)] * 3).ravel()
        pos = np.searchsorted(view(mk), view(allk))
        pos = np.clip(pos, 0, len(mk) - 1)
        hit = (mk[pos] == allk).all(1)
        flat[hit] = new[mvo[pos[hit]]]
        P = flat.reshape(P.shape)
    stats[f"v-groove {e['name']} (LOD{lvl})"] = (f"{moved} channel vertices moved (of {len(V)}), "
                                                 f"max {np.abs(new - V).max() * 1000:.1f} mm")
    return P


def _ext_groove(P, K, kinds, e):
    """Registry exterior_replace "groove_ao" [{"boxes": [[x0, y0, z0, x1, y1, z1]], "axis": [x, y, z] (the panels' outward
    normal; "mirror": true takes x's sign from the face's side), "depth": m, "ao": a}]: the paint faces of a shut line's
    channel - its walls (turned more than 40 degrees off the axis) and its floor (more than depth below the highest paint
    within 15 mm round) - for an AO cap, so the channel reads as one shaded line, as FM2023's V-shaped shut lines do."""
    import numpy as np
    kp = kinds.index("paint")
    c = P.mean(1)
    inbox = np.zeros(len(P), bool)
    for bx in e["boxes"]:
        inbox |= ((c >= np.array(bx[:3])) & (c <= np.array(bx[3:]))).all(1)
    sel = np.nonzero(inbox & (K == kp))[0]
    out = np.zeros(len(P), bool)
    if not len(sel):
        return out
    ax = np.tile(np.array(e["axis"], float), (len(sel), 1))
    if e.get("mirror"):
        ax[:, 0] *= np.where(c[sel, 0] < 0, -1.0, 1.0)
    ax /= np.linalg.norm(ax, axis=1)[:, None]
    fn = np.cross(P[sel, 1] - P[sel, 0], P[sel, 2] - P[sel, 0])
    fn /= np.linalg.norm(fn, axis=1)[:, None] + 1e-15
    # the channel's faces are small: a panel's own big faces (a door skin's, 5-20 cm) are never part of it, though their
    # centres sit below their corners on a curved panel
    edge = np.max([np.linalg.norm(P[sel, a] - P[sel, b], axis=1) for a, b in ((0, 1), (1, 2), (2, 0))], axis=0)
    small = edge < float(e.get("max_edge", 0.02))
    wall = (np.abs((fn * ax).sum(1)) < 0.77) & small
    h = (c[sel] * ax).sum(1)
    pts = P[sel].reshape(-1, 3)
    hp = (pts * np.repeat(ax, 3, axis=0)).sum(1)
    deep = np.zeros(len(sel), bool)
    for i in range(len(sel)):
        lateral = pts - c[sel[i]]
        lateral -= np.outer(lateral @ ax[i], ax[i])
        near = (lateral ** 2).sum(1) < 0.015 ** 2
        deep[i] = near.any() and hp[near].max() - h[i] > float(e["depth"])
    out[sel[wall | (deep & small)]] = True
    return out


def _ext_lining_as(P, K, kinds, e, lvl, stats):
    """Registry "lining_as" {"boxes": [[x0, y0, z0, x1, y1, z1]], "from": kind, "to": kind, "rings": n, "axis": [x, y, z]}:
    the shut lines'
    lining dressed as another kind - faces of `from` in the boxes sharing a corner with a `to` face, `rings` steps deep,
    facing along `axis` (within 60 degrees either way: the walls across the gap, not a window seal along it)
    (the other model lines its door and bonnet shut lines with its black plastic: in FM4 a black band wider than the gap,
    where FM2023's shut lines are body colour shaded by their AO)."""
    import numpy as np
    if e["from"] not in kinds or e["to"] not in kinds:
        return K
    kf, kt = kinds.index(e["from"]), kinds.index(e["to"])
    c = P.mean(1)
    inbox = np.zeros(len(P), bool)
    for bx in e["boxes"]:
        inbox |= ((c >= np.array(bx[:3])) & (c <= np.array(bx[3:]))).all(1)
    if e.get("axis"):
        fn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
        fn /= np.linalg.norm(fn, axis=1)[:, None] + 1e-15
        ax = np.array(e["axis"], float)
        inbox &= np.abs(fn @ (ax / np.linalg.norm(ax))) > 0.5
    K = K.copy()
    key = lambda p: tuple(np.round(p * 1e4).astype(int))
    n = 0
    for _ in range(e.get("rings", 1)):
        to_keys = {key(p) for f in np.nonzero(K == kt)[0] for p in P[f]}
        flip = [f for f in np.nonzero((K == kf) & inbox)[0] if any(key(p) in to_keys for p in P[f])]
        K[flip] = kt
        n += len(flip)
    stats[f"lining as {e['to']} (LOD{lvl})"] = n
    return K


def _ext_raised_badges(src, spec, added, to_fm4, stats):
    """Registry exterior_replace "raised_badges": raised letters from another FM2023 car's emblem file, set on the new
    shape - each {"from": that car's zip name (a donor car), "file": its emblem file (bumperREmblem_a), "name": the
    new file's base, "select": {"u": [u0, u1], "v": [v0, v1]} (its letters kept by their centre's place in the emblem's
    box, 0..1 left to right and bottom to top: PORSCHE without the model name below), "centre": [x, y, z] (the source
    car space), "width": metres (the kept letters' width), "stand": metres the letters' tops stand off the panel (optional), "fm4": [FM4 material, [r, g, b, a]] optional}.  The emblem's
    plane (its points' least-variance axis, facing as its faces) turned onto the panel's (a rotation: never mirrored),
    scaled to the width; each letter's foot seated EXT_BADGE_LIFT off the panel of its level and its relief kept above it;
    the panel's AO and full-damage offset; its own smooth normals; drawn at EXT_RAISED_LEVELS (that car's lower levels are
    pictures of its own sheet)."""
    import numpy as np
    level_faces = defaultdict(list)
    for part_, levels in added.items():
        for lvl_, ts_ in levels.items():
            level_faces[lvl_] += [(t_, part_) for t_ in ts_]
    for b in spec.get("raised_badges", ()):
        zp = Path(src.zip).parent / f"{b['from']}.zip"
        if not zp.is_file():
            raise ConvError(f"registry exterior_replace raised_badges: no {zp}")
        tris = []
        for rel, data in modelbin.entries(str(zp), (f"*/{b['file']}.modelbin",)):
            if "__slod" in rel.lower():
                continue
            md = modelbin.Model(data)
            mats = {mid: src.lib.resolve(name, md.material_data[mid]) for mid, name in md.materials.items()}
            for m in md.meshes:
                if "0" not in m["levels"]:
                    continue
                mat = mats.get(m["material"]) or Mat("?")
                for tri in md.triangles(m):
                    p = [(x, y, -z) for x, y, z in tri]
                    t = Tri((p[0], p[2], p[1]), mat)
                    if t.fn is not None:
                        tris.append(t)
        if not tris:
            raise ConvError(f"registry exterior_replace raised_badges: no LOD0 faces in {b['from']} {b['file']}")
        P = np.array([p for t in tris for p in t.p])
        c0 = P.mean(0)
        w_, V_ = np.linalg.eigh(np.cov((P - c0).T))
        n0 = V_[:, 0]
        if np.dot(np.sum([np.array(t.fn) * t.area for t in tris], axis=0), n0) < 0:
            n0 = -n0
        h0 = np.array([1.0, 0.0, 0.0]) - n0[0] * n0
        h0 /= np.linalg.norm(h0)
        v0 = np.cross(n0, h0)
        # letters: pieces of shared corners; kept by their centre's place in the emblem's box
        parent = list(range(len(tris)))

        def find(a):
            while parent[a] != a:
                parent[a] = parent[parent[a]]
                a = parent[a]
            return a
        seen = {}
        for i, t in enumerate(tris):
            for p in t.p:
                k = _key(p)
                if k in seen:
                    ra, rb = find(seen[k]), find(i)
                    if ra != rb:
                        parent[rb] = ra
                else:
                    seen[k] = i
        piece = [find(i) for i in range(len(tris))]
        S, T_ = (P - c0) @ h0, (P - c0) @ v0
        su, tv = (S - S.min()) / max(1e-9, np.ptp(S)), (T_ - T_.min()) / max(1e-9, np.ptp(T_))
        pc = defaultdict(list)
        for i in range(len(tris)):
            pc[piece[i]] += [3 * i, 3 * i + 1, 3 * i + 2]
        sel = b.get("select", {})
        (ua, ub), (va, vb) = sel.get("u", (0.0, 1.0)), sel.get("v", (0.0, 1.0))
        keep_piece = {pid for pid, ix in pc.items() if ua <= su[ix].mean() <= ub and va <= tv[ix].mean() <= vb}
        kept = [i for i in range(len(tris)) if piece[i] in keep_piece]
        if not kept:
            raise ConvError(f"registry exterior_replace raised_badges: {b['name']}: nothing in its select box")
        Pk = np.array([p for i in kept for p in tris[i].p])
        sk, tk = (Pk - c0) @ h0, (Pk - c0) @ v0
        c_src = c0 + h0 * (sk.min() + sk.max()) / 2 + v0 * (tk.min() + tk.max()) / 2
        scale = b["width"] / max(1e-6, np.ptp(sk))
        # each letter in its own frame (its points' least-variance axis: the panel under it, which on the other car's
        # curved panel leans off the emblem's mean plane), so its foot sits flat and its relief stands up from the panel
        frame = {}
        for pid in keep_piece:
            Q = np.array([p for i in kept if piece[i] == pid for p in tris[i].p])
            cq = Q.mean(0)
            _, Vq = np.linalg.eigh(np.cov((Q - cq).T))
            nq = Vq[:, 0] if np.dot(Vq[:, 0], n0) >= 0 else -Vq[:, 0]
            hq = np.array([1.0, 0.0, 0.0]) - nq[0] * nq
            hq /= np.linalg.norm(hq)
            vq = np.cross(nq, hq)
            frame[pid] = (cq, hq, vq, nq, float(((Q - cq) @ nq).min()), float(np.ptp((Q - cq) @ vq)), float(np.ptp((Q - cq) @ nq)))
        ct = np.array(to_fm4(tuple(b["centre"])))
        near = [(w, pt) for w, pt in level_faces.get(0, ()) if np.linalg.norm(np.array(w.centroid()) - ct) < max(0.05, b["width"] * 0.6)]
        if not near:
            raise ConvError(f"registry exterior_replace raised_badges: no panel faces round {b['centre']}")
        nt = np.sum([np.array(w.fn) * w.area for w, _ in near], axis=0)
        nt /= np.linalg.norm(nt)
        ht = np.array([1.0, 0.0, 0.0]) - nt[0] * nt
        ht /= np.linalg.norm(ht)
        vt = np.cross(nt, ht)
        mid = Counter(pt for _, pt in near).most_common(1)[0][0]
        meshes = []
        for lvl in EXT_RAISED_LEVELS:
            panel = [w for w, _ in level_faces.get(int(lvl), ()) if np.linalg.norm(np.array(w.centroid()) - ct) < b["width"]]
            nearp = _ExtNearest(panel, cell=0.02) if panel else None
            out = []
            for i in kept:
                t = tris[i]
                q, aos, dms = [], [], []
                cq, hq, vq, nq, emin, _, depth = frame[piece[i]]
                dc = cq - c_src
                at = ct + scale * ((dc @ h0) * ht + (dc @ v0) * vt)
                for p in t.p:
                    d = np.array(p) - cq
                    rel_h = float(d @ nq) - emin
                    # "stand": the letter's top that far off the panel, the rest of its depth set into it (FM2023 sinks its
                    # letters, for example a stand of 2.0 mm proud of an 8.5 mm depth), else its foot on EXT_BADGE_LIFT
                    up = (b["stand"] - scale * (depth - rel_h)) if "stand" in b else (EXT_BADGE_LIFT + scale * rel_h)
                    base = at + scale * ((d @ hq) * ht + (d @ vq) * vt)
                    a_, dm_ = 1.0, (0.0, 0.0, 0.0)
                    nn = nt
                    if nearp is not None:
                        ii, ww, _ = nearp.query([base])
                        if ii[0] >= 0:
                            w_ = panel[ii[0]]
                            base = sum(ww[0][k] * np.array(w_.p[k]) for k in range(3))
                            nn = np.array(norm(tuple(sum(ww[0][k] * np.array(w_.n[k]) for k in range(3)))) or w_.fn)
                            a_ = sum(ww[0][k] * (w_.ao[k] if w_.ao else 1.0) for k in range(3))
                            dm_ = tuple(sum(ww[0][k] * (w_.dmg[k][j] if w_.dmg else 0.0) for k in range(3)) for j in range(3))
                    q.append(tuple(base + nn * up))
                    aos.append(a_)
                    dms.append(dm_)
                g = Tri(tuple(q), t.src, tuple(aos))
                if g.fn is None:
                    continue
                if any(c for v in dms for c in v):
                    g.dmg = tuple(dms)
                out.append(g)
            smooth_normals_subset(out, out, False, CREASE_DEG)
            meshes.append((f"{b['name']}_lod{lvl}", frozenset({lvl}), out))
        base_name = b["name"].lower()
        src.files[base_name] = (mid, False, meshes)
        if b.get("fm4"):
            for m in {t.src.name.lower() for t in tris}:
                src.material_overrides[(base_name, m)] = (b["fm4"][0], tuple(b["fm4"][1]))
        Q = np.array([p for t in meshes[0][2] for p in t.p])
        stats[f"raised badge {b['name']}"] = (f"{len(kept)} of {b['from']} {b['file']}'s {len(tris)} LOD0 faces "
                                             f"({len(keep_piece)} letters) x{scale:.2f} to {b['width']} m at {b['centre']} on "
                                             f"{mid}, levels {EXT_RAISED_LEVELS}; letters {scale * min(f[5] for f in frame.values()) * 100:.1f}-"
                                             f"{scale * max(f[5] for f in frame.values()) * 100:.1f} cm tall, relief "
                                             f"{scale * min(f[6] for f in frame.values()) * 1000:.1f}-{scale * max(f[6] for f in frame.values()) * 1000:.1f} mm")


def decal_crop(src, specs, report):
    """Registry "decal_crop" [{"file": base, "material": FM2023 material, "u": [u0, u1]}]: a decal's picture cut to a share
    of its width (its UV0's u range, per piece) and the kept part moved back to the piece's centre - the shorter name out of the source's
    script (a port's rear console embroidery, it read as the source's name, not
    its own).  Optional, each left out = as before (a manual car's console switch row, a manual's buttons out of the
    source's PDK row):
      "box": [x0, y0, z0, x1, y1, z1] - only the pieces whose centre lies in it (the source's car space);
      "v": [v0, v1] - the share of the picture's height kept as well (from the piece's smallest v);
      "drop": true - the pieces left out;
      "copy": true - the edit made on a copy of the pieces (the pieces stay as they were);
      "texture": a game path and "uv": [u0, u1, v0, v1] - the pieces' picture re-pointed: their UV0 box mapped onto this box
        of that texture (FM2023's own symbol sheets, read from the player's install), on a copy of the material named "name";
      "move": [dx, dy, dz] - the pieces moved by this (the source's car space) after the crop."""
    import numpy as np
    for e in specs or ():
        base, mname = e["file"].lower(), e["material"].lower()
        if base not in src.files:
            raise ConvError(f"registry decal_crop: no source file {e['file']}")
        part, interior, meshes = src.files[base]
        n_in = n_out = 0
        new_meshes = []
        made_new, tail = [], []         # pieces on the re-pointed material: a mesh of their own (a triangle list's first
        box = e.get("box")              # triangle names the decal picture its whole list is baked from)
        new_mat = None
        if e.get("texture"):
            m0 = next((t.src for _, _, ts in meshes for t in ts if t.src.name.lower() == mname), None)
            if m0 is None:
                raise ConvError(f"registry decal_crop: no material {e['material']} in {e['file']}")
            eff = dict(m0.eff)
            eff[modelbin.PARAM_BASE_TEXTURE] = (6, e["texture"])
            new_mat = Mat(e.get("name") or m0.name, m0.base, m0.shader, m0.family, m0.colour, eff)

        def in_box(g):
            if box is None:
                return True
            c = np.mean([p for t in g for p in t.p], axis=0)
            s = (c[0], c[1] - src.dy, -(c[2] - src.dz))          # FM4 model space -> the source's car space
            return all(box[k] <= s[k] <= box[3 + k] for k in range(3))
        for name, lv, ts in meshes:
            keep, todo = [], []
            for t in ts:
                (todo if t.src.name.lower() == mname and t.uv0 else keep).append(t)
            # pieces: the decal's quads, by shared corners
            groups = []
            for t in todo:
                ks = {_key(p) for p in t.p}
                hit = [g for g in groups if g[0] & ks]
                if hit:
                    g0 = hit[0]
                    for g in hit[1:]:
                        g0[0].update(g[0])
                        g0[1].extend(g[1])
                        groups.remove(g)
                    g0[0].update(ks)
                    g0[1].append(t)
                else:
                    groups.append([set(ks), [t]])
            for _, g in groups:
                if not in_box(g):
                    keep.extend(g)
                    continue
                if e.get("copy"):
                    keep.extend(g)
                if e.get("drop"):
                    n_in += len(g)
                    continue
                cut = g
                c0 = np.mean([p for t in g for p in t.p], axis=0)
                for axis, share in ((0, e.get("u")), (1, e.get("v"))):
                    if share is None:
                        continue
                    ss = [q[axis] for t in cut for q in t.uv0]
                    slo, shi = min(ss), max(ss)
                    lo, hi = slo + share[0] * (shi - slo), slo + share[1] * (shi - slo)
                    clipped = []
                    for t in cut:
                        s_of = (lambda tt, ax: (lambda p: sum(w * tt.uv0[k][ax] for k, w in
                                                              enumerate(_ext_plane_bary(tuple(p), tt)))))(t, axis)
                        clipped += _clip_tri_band(t, s_of, lo, hi)
                    cut = clipped
                if not cut:
                    continue
                c1 = np.mean([p for t in cut for p in t.p], axis=0)
                sh = c0 - c1
                if e.get("move"):
                    d = e["move"]
                    sh = sh + np.array((d[0], d[1], -d[2]))      # the source's car space -> FM4 (z mirrored)
                if new_mat is not None:
                    us_ = [q[0] for t in cut for q in t.uv0]
                    vs_ = [q[1] for t in cut for q in t.uv0]
                    a0, a1, b0, b1 = min(us_), max(us_), min(vs_), max(vs_)
                    t0, t1, t2, t3 = e["uv"]
                for t in cut:
                    g2 = Tri(tuple(tuple(np.array(p) + sh) for p in t.p), new_mat or t.src, t.ao)
                    for a, _ in _TRI_ATTRS:
                        setattr(g2, a, getattr(t, a))
                    if new_mat is not None:
                        g2.uv0 = tuple((t0 + (q[0] - a0) / (a1 - a0) * (t1 - t0), t2 + (q[1] - b0) / (b1 - b0) * (t3 - t2))
                                       for q in t.uv0)
                    g2.mat, g2.swatch = t.mat, t.swatch
                    (keep if new_mat is None else made_new).append(g2)
                n_in += len(g)
                n_out += len(cut)
            new_meshes.append((name, lv, keep))
            if made_new:
                tail.append((f"{name} {new_mat.name}", lv, made_new))
                made_new = []
        # after every source mesh, so the source meshes keep their indices (Source.mesh_part is keyed by them)
        src.files[base] = (part, interior, new_meshes + tail)
        if set(e) <= {"file", "material", "u"}:
            report[f"decal crop {e['file']}"] = (f"{e['material']}: {n_in} faces cut to u {e['u'][0]:.3f}-{e['u'][1]:.3f} of "
                                                f"each picture, {n_out} kept, re-centred")
        else:
            what = ", ".join(f"{k} {e[k]}" for k in ("box", "u", "v", "move", "uv") if e.get(k) is not None)
            what += "".join(f", {k}" for k in ("drop", "copy") if e.get(k))
            if e.get("texture"):
                what += f", picture {e['texture'].rsplit(chr(92), 1)[-1]} as {new_mat.name}"
            key = f"decal edits {e['file']}"
            report[key] = ((report[key] + "; ") if key in report else "") + (
                f"{e['material']}: {n_in} faces ({what}), {n_out} made")


def _ext_plane_bary(p, t):
    """Barycentric weights of point p on triangle t's plane (outside the triangle too)."""
    a, b, c = t.p
    v0, v1, v2 = vsub(b, a), vsub(c, a), vsub(p, a)
    d00, d01, d11 = dot(v0, v0), dot(v0, v1), dot(v1, v1)
    d20, d21 = dot(v2, v0), dot(v2, v1)
    den = d00 * d11 - d01 * d01
    if abs(den) < 1e-30:
        return (1.0, 0.0, 0.0)
    v = (d11 * d20 - d01 * d21) / den
    w = (d00 * d21 - d01 * d20) / den
    return (1 - v - w, v, w)


def _ext_crease_normals(faces, e, to_src):
    """Registry exterior_replace "crease_normals" [{"boxes": [[x0, y0, z0, x1, y1, z1]] (source car space), "min_deg": d,
    "select_boxes": [[...]], "radius_mm": r, "fade_mm": f}] (LOD0, the other model's faces as it has them): a feature line
    on a coarse surface shaded as one hard line with each side smooth.  The hard edges: every edge folding over
    EXT_CREASE_DEG, and the chains of edges folding over d (edges joined at their ends) that reach into a select box -
    the crease itself, not the shallow folds of the faces beside it.  Every corner of a face in a box takes the
    area-weighted mean normal of the faces within r of it reached from its face without crossing a hard edge (a smooth
    fit of its side of the surface, whatever its triangles), faded to its own normal over f inside the box's edge.
    A port's rear bumper crease above the side vents: its long slivers drew a dark wedge smoothed across the
    fold, then flat facets with every 18-degree fold of the face below made hard (smooth_normals)."""
    import numpy as np
    boxes = [np.array(b, float) for b in e["boxes"]]
    sel_boxes = [np.array(b, float) for b in e.get("select_boxes", ())]
    r = float(e.get("radius_mm", 25.0)) / 1000
    fade = float(e.get("fade_mm", 15.0)) / 1000
    lim = math.cos(math.radians(float(e.get("min_deg", 15.0))))
    hard_lim = math.cos(math.radians(EXT_CREASE_DEG))

    def inbox(p, bs, grow=0.0):
        q = to_src(p)
        return any(all(b[k] - grow <= q[k] <= b[k + 3] + grow for k in range(3)) for b in bs)

    def depth_in(p):
        """distance inside the nearest box containing p (0 outside every box)"""
        q = to_src(p)
        best = 0.0
        for b in boxes:
            if all(b[k] <= q[k] <= b[k + 3] for k in range(3)):
                best = max(best, min(min(q[k] - b[k], b[k + 3] - q[k]) for k in range(3)))
        return best
    # the paint alone (the lamps' lenses, the vents' grilles and the shut lines' linings are other surfaces)
    near = [t for t in faces if t.fn is not None and t.src.family == "paint" and inbox(t.centroid(), boxes, r + 0.05)]
    # every face with a corner in a box (a corner takes one value whichever face it is drawn with: no seam at the box)
    own = [t for t in near if any(inbox(p, boxes) for p in t.p)]
    if not own:
        return {"crease_normals: faces": 0}
    edges = defaultdict(list)                      # welded edge -> faces
    at = {}                                        # welded corner -> its position
    for i, t in enumerate(near):
        ks = [_key(p) for p in t.p]
        for a in range(3):
            edges[tuple(sorted((ks[a], ks[(a + 1) % 3])))].append(i)
            at[ks[a]] = t.p[a]
    hard = set()
    cand = {}
    if "hard_over_deg" in e:
        hard_lim = math.cos(math.radians(float(e["hard_over_deg"])))
    fold = {}
    for ed, fs in edges.items():
        if len(fs) != 2:
            continue
        d = dot(near[fs[0]].fn, near[fs[1]].fn)
        fold[ed] = math.degrees(math.acos(max(-1.0, min(1.0, d))))
        if d < hard_lim:
            hard.add(ed)
        if d < lim and not e.get("path"):
            cand[ed] = fs
    n_path = 0
    path_start = None
    if e.get("path"):
        # "path": [[x, y, z], ...] (source space): the line as one edge path through these points, each leg the cheapest
        # route over the welded edges (cost: length x exp(-fold / 8 degrees) - along the fold where it is weak too)
        import heapq
        adj = defaultdict(list)
        for ed, fs in edges.items():
            L = math.dist(at[ed[0]], at[ed[1]])
            w = L * math.exp(-fold.get(ed, 0.0) / 8.0)
            adj[ed[0]].append((ed[1], w, ed))
            adj[ed[1]].append((ed[0], w, ed))
        vk = list(at)
        vs = np.array([to_src(at[k]) for k in vk])
        ends = [vk[int(np.argmin(((vs - np.array(q)) ** 2).sum(1)))] for q in e["path"]]
        path_start = at[ends[0]]
        for s_, t_ in zip(ends, ends[1:]):
            direct = tuple(sorted((s_, t_)))
            if direct in edges:
                # neighbouring points: their own edge (a cheaper detour over a stronger fold beside it would zigzag)
                hard.add(direct)
                n_path += 1
                continue
            dist, prev, pq = {s_: 0.0}, {}, [(0.0, s_)]
            while pq:
                d_, u = heapq.heappop(pq)
                if u == t_:
                    break
                if d_ > dist.get(u, 1e18):
                    continue
                for v, w, ed in adj[u]:
                    if d_ + w < dist.get(v, 1e18):
                        dist[v], prev[v] = d_ + w, (u, ed)
                        heapq.heappush(pq, (d_ + w, v))
            if t_ not in prev and t_ != s_:
                raise ConvError(f"registry exterior_replace crease_normals {e.get('name', '')}: no edge path")
            u = t_
            while u != s_:
                u, ed = prev[u]
                hard.add(ed)
                n_path += 1
    # chains of candidate edges, kept where one of their edges' middles lies in a select box
    by_v = defaultdict(list)
    for ed in cand:
        by_v[ed[0]].append(ed)
        by_v[ed[1]].append(ed)
    seen, n_chain = set(), 0
    for ed in cand:
        if ed in seen:
            continue
        stack, comp = [ed], []
        while stack:
            x = stack.pop()
            if x in seen:
                continue
            seen.add(x)
            comp.append(x)
            for v in x:
                stack += [y for y in by_v[v] if y not in seen]
        if any(inbox(tuple((a + b) / 2 for a, b in zip(at[x[0]], at[x[1]])), sel_boxes) for x in comp):
            hard.update(comp)
            n_chain += len(comp)
    nbr = defaultdict(list)                        # face -> faces across a soft edge
    nbr_all = defaultdict(list)                    # face -> faces across any edge (the line faded out: path_fade_mm)
    for ed, fs in edges.items():
        if len(fs) == 2:
            nbr_all[fs[0]].append(fs[1])
            nbr_all[fs[1]].append(fs[0])
            if ed not in hard:
                nbr[fs[0]].append(fs[1])
                nbr[fs[1]].append(fs[0])
    # "path_fade_mm": the line fades in from its first point over this distance - each corner within it takes its side's
    # fit blended (smoothstep) with the fit across the line, so the line dies into the face instead of stopping (the
    # a port's vent recess top, which on the car fades out above the reflector's inboard end)
    fade_in = float(e.get("path_fade_mm", 0.0)) / 1000
    index = {id(t): i for i, t in enumerate(near)}
    cen = [t.centroid() for t in near]
    around = defaultdict(list)                     # welded corner -> its faces
    for i, t in enumerate(near):
        for p in t.p:
            around[_key(p)].append(i)

    def near_d(f, p):
        return min(math.dist(q, p) for q in list(near[f].p) + [cen[f]])
    TP = np.array([t.p for t in near], float)
    bw = np.array([(i / 4, j / 4) for i in range(5) for j in range(5 - i)])       # 15 points a face
    samples = TP[:, None, 0] + bw[None, :, :1] * (TP[:, None, 1] - TP[:, None, 0]) + \
        bw[None, :, 1:] * (TP[:, None, 2] - TP[:, None, 0])
    areas = np.array([t.area for t in near])
    fns = np.array([t.fn for t in near])
    fits = {}
    changed = 0
    for t in own:
        i0 = index[id(t)]
        ns = []
        for c, p in enumerate(t.p):
            kv = _key(p)
            # this corner's side: its face's fan round the corner across soft edges (the same set from every face of it)
            fan, stack = {i0}, [i0]
            ring = set(around[kv])
            while stack:
                f = stack.pop()
                for g in nbr[f]:
                    if g in ring and g not in fan:
                        fan.add(g)
                        stack.append(g)
            ck = (kv, frozenset(fan))

            def fit(seed, links):
                # that side's faces within r of the corner, reached across soft edges; each face's normal weighted by
                # a Gaussian (sigma r / 3) over points spread across it (its area shared among them) - the surface's
                # normal field smoothed, continuous from corner to corner whatever its triangles
                got, stack = set(seed), list(seed)
                while stack:
                    f = stack.pop()
                    for g in links[f]:
                        if g not in got and near_d(g, p) <= r:
                            got.add(g)
                            stack.append(g)
                gl = sorted(got)
                Sm = samples[gl]                                    # (faces, k, 3)
                d2 = ((Sm - np.array(p)) ** 2).sum(2)
                w = (np.exp(-d2 / (r / 3.0) ** 2).mean(1) * areas[gl])[:, None]
                return norm(tuple((w * fns[gl]).sum(0))) or t.fn
            if ck not in fits:
                fits[ck] = fit(fan, nbr)
            n_fit = fits[ck]
            if fade_in > 0 and path_start is not None:
                b = min(1.0, math.dist(p, path_start) / fade_in)
                b = b * b * (3.0 - 2.0 * b)
                if b < 1.0:
                    ka = (kv, "all")
                    if ka not in fits:
                        fits[ka] = fit(set(around[kv]), nbr_all)
                    n_fit = norm(tuple(b * n_fit[k] + (1 - b) * fits[ka][k] for k in range(3))) or n_fit
            a = depth_in(p) / fade if fade > 0 else 1.0
            a = min(1.0, max(0.0, a))
            a = a * a * (3.0 - 2.0 * a)
            old = t.n[c] if t.n else t.fn
            ns.append(norm(tuple(a * n_fit[k] + (1 - a) * old[k] for k in range(3))) or n_fit)
        t.n = ns
        changed += 1
    out = {f"crease_normals {e.get('name', '')}".rstrip() + ": faces": changed,
           f"crease_normals {e.get('name', '')}".rstrip() + ": hard chain edges": n_chain}
    if e.get("path"):
        out[f"crease_normals {e.get('name', '')}".rstrip() + ": path edges"] = n_path
    return out


def add_paint_band(src, cfg, report):
    """Registry "paint_band" (paint_band_pieces): the band's pieces laid on the outside paint of every level, each piece in
    a file of its panel's FM4 part (paint_band_<part>), so it moves and dents with it.  Kind "black": FM4's black_glass in
    cfg["black"] (an opaque gloss black: a vinyl's black, fixed whatever the paint); kind "stripe": the paint shader at
    the stripe's UV (PAINT_BAND_POINT_MATERIALS), so it takes the factory colour's stripe tint."""
    global PAINT_BAND_POINT_MATERIALS, PAINT_BAND_BLACK
    faces, paint_mat = [], None
    for base, (part, interior, meshes) in list(src.files.items()):
        if interior:
            continue
        for mi, (_, lv, tris) in enumerate(meshes):
            own_part = src.mesh_part.get((base, mi), part)
            levels = sorted(int(l) for l in lv)
            for t in tris:
                if t.src.family != "paint" or not t.n or t.src.name.lower() in STRIPE_MATERIALS:
                    continue
                paint_mat = paint_mat or t.src
                for l in levels:
                    faces.append((t.p, t.n, t.ao, t.dmg, own_part, l))
    if paint_mat is None:
        raise ConvError("registry paint_band: no outside paint")

    def to_src(p):
        return (p[0], p[1] - src.dy, -(p[2] - src.dz))
    word = None
    if cfg.get("lettering"):
        lt = cfg["lettering"]
        zp = Path(src.zip).parent / f"{lt['from']}.zip"
        if not zp.is_file():
            raise ConvError(f"registry paint_band lettering: no {zp}")
        word = band_lettering_polys(zp, lt)
    pieces = paint_band_pieces(faces, cfg, to_src, word)
    black = Mat("paint_band_black", family="standard", colour=tuple(cfg.get("black", (9, 9, 9))))
    letters = Mat("paint_band_letters", paint_mat.base, paint_mat.shader, "paint", paint_mat.colour, paint_mat.eff)
    PAINT_BAND_POINT_MATERIALS = frozenset({letters.name})
    PAINT_BAND_BLACK = tuple(cfg.get("black", (9, 9, 9))) + (255,)
    by = defaultdict(lambda: defaultdict(list))
    n = Counter()
    for part, lvl, kind, p, ns, ao, dmg in pieces:
        t = Tri(p, letters if kind == "stripe" else black, ao)
        if t.fn is None:
            continue
        t.n = ns
        t.dmg = dmg if dmg and any(c for v in dmg for c in v) else None
        by[part][lvl].append(t)
        n[(kind, lvl)] += 1
    for part, levels in by.items():
        base = f"paint_band_{part.lower()}"
        src.files[base] = (part, False, [(f"paint_band_lod{l}", frozenset({str(l)}), ts) for l, ts in sorted(levels.items())])
        # "black_material": the black pieces' FM4 material (default black_glass, a fixed gloss black whatever its texels
        # hold: FM4's own cars lay it on white or grey texels).  "badge" takes its colour from the sheet's cell, so a
        # colour's own body texture (colours_extra band_texture) can recolour the bars
        src.material_overrides[(base, black.name)] = (cfg.get("black_material", "black_glass"),
                                                      tuple(cfg.get("black", (9, 9, 9))) + (255,))
    report["paint band"] = (f"{len(cfg.get('shapes') or cfg['sides'][0].get('shapes', ()))} shapes on "
                            f"{len(cfg['sides'])} sides" +
                            (f", lettering {len(word)} triangles from {cfg['lettering']['from']} "
                             f"{cfg['lettering']['file']}" if word else "") + ", lifted "
                            f"{', '.join(str(v) for v in cfg.get('lift_mm', (1.5, 1.5, 2.0, 3.0, 4.0, 4.0)))} mm by level; "
                            f"parts {', '.join(sorted(by))}; triangles " +
                            ", ".join(f"{k} LOD{l} {v}" for (k, l), v in sorted(n.items())))


def _ext_seal_cuts(added, kids, capped, stats):
    """Registry exterior_replace "seal_island_cuts": true - the LOD0 faces beside a paint face cut at livery island edges
    (halved into four, its new corners on its edges' midpoints) split at those corners too, so no corner hangs on another
    face's edge: such T-junctions rasterize as pinholes along the cut, the dark behind showing through as a row of specks
    (a manual car's front wing).  Each split face becomes a fan round its centre; its per-corner AO,
    damage and livery layout interpolated along its edges; its normals later from its whole face as every cut face's."""
    whole_of = {id(t): wt for t, wt in kids}
    hang = {}
    for t, wt in kids:
        if t.p != wt.p:
            wk = {_key(p) for p in wt.p}
            for p in t.p:
                if _key(p) not in wk:
                    hang[_key(p)] = p
    if not hang:
        return
    cell = 0.02
    grid = defaultdict(list)
    for p in hang.values():
        grid[tuple(int(math.floor(p[k] / cell)) for k in range(3))].append(p)
    cap_of = {id(t): c for t, c in capped}

    def lerp(a, b, s):
        if a is None or b is None:
            return None
        if isinstance(a, (int, float)):
            return a + (b - a) * s
        return tuple(lerp(x, y, s) for x, y in zip(a, b))

    def corner_attr(t, name):
        v = getattr(t, name)
        return None if v is None else list(v)

    def on_edge(a, b):
        """hanging corners strictly inside segment a-b, sorted along it: [(s, p)]."""
        lo = [int(math.floor(min(a[k], b[k]) / cell)) for k in range(3)]
        hi = [int(math.floor(max(a[k], b[k]) / cell)) for k in range(3)]
        ab = vsub(b, a)
        l2 = dot(ab, ab)
        if l2 < 1e-16:
            return []
        out = []
        for i in range(lo[0], hi[0] + 1):
            for j in range(lo[1], hi[1] + 1):
                for k in range(lo[2], hi[2] + 1):
                    for p in grid.get((i, j, k), ()):
                        s = dot(vsub(p, a), ab) / l2
                        if s <= 1e-6 or s >= 1 - 1e-6:
                            continue
                        q = vsub(p, tuple(a[m] + ab[m] * s for m in range(3)))
                        if dot(q, q) < 1e-12:
                            out.append((s, p))
        return sorted(out)
    split = 0
    for part, levels in added.items():
        ts = levels.get(0)
        if not ts:
            continue
        new = []
        for t in ts:
            extra = [on_edge(t.p[e], t.p[(e + 1) % 3]) for e in range(3)]
            if not any(extra):
                new.append(t)
                continue
            attrs = {n: corner_attr(t, n) for n in ("ao", "dmg", "liv", "uv", "uv0", "uv1")}
            # the polygon round the face: each corner, then its edge's hanging corners
            poly = []
            for e in range(3):
                a, b = e, (e + 1) % 3
                poly.append((t.p[a], {n: (v[a] if v else None) for n, v in attrs.items()}))
                for s, p in extra[e]:
                    poly.append((p, {n: (lerp(v[a], v[b], s) if v else None) for n, v in attrs.items()}))
            cen = t.centroid()
            cattr = {}
            for n, v in attrs.items():
                cattr[n] = None if not v else lerp(lerp(v[0], v[1], 0.5), v[2], 1.0 / 3.0)
            wt = whole_of.get(id(t))
            cap = cap_of.get(id(t))
            for i in range(len(poly)):
                (p1, a1), (p2, a2) = poly[i], poly[(i + 1) % len(poly)]
                g = Tri((cen, p1, p2), t.src)
                if g.fn is None:
                    continue
                g.mat, g.swatch = t.mat, t.swatch
                for n in attrs:
                    if attrs[n] is not None:
                        setattr(g, n, (cattr[n], a1[n], a2[n]))
                new.append(g)
                if wt is not None:
                    kids.append((g, wt))
                if cap is not None:
                    capped.append((g, cap))
            split += 1
        levels[0] = new
    stats["faces split at hanging corners (seal_island_cuts)"] = split


def exterior_replace(src, spec, report):
    """Registry "exterior_replace" {"data": folder under DATA, "keep_files": [source files kept], "keep_materials": [their
    materials kept in the other files: the undercarriage], "part_files": [files whose FM4 parts the new faces take],
    "classes": {kind: {"file": base or [left, right], "material": name, "part": "nearest" or omitted (the file's),
    "fm4": [FM4 material, [r, g, b, a]] optional}}, "uv0": {kind: "grille" | "mirror"}, "uv0_density": {kind: repeats per
    metre for a "grille" kind's box mapping (default: the source grille's own)}, "skip_kinds": [kinds left out:
    the other model's badges, where the kept source's own badge files stand], "skip_boxes": [{"kinds": [...], "box": [x0, y0,
    z0, x1, y1, z1]}: faces of those kinds with every corner in the box (the source's car space) left out - the other
    model's cabin pieces, where the source's cockpit has its own]}."""
    import numpy as np
    d = DATA / spec["data"]
    if not (d / "lod0.npz").is_file():
        raise ConvError(f"registry exterior_replace: no {d / 'lod0.npz'} (made by the car's exterior prep)")
    keep = {b.lower() for b in spec["keep_files"]}
    keep_mats = {m.lower() for m in spec.get("keep_materials", ())}
    skip_kinds = set(spec.get("skip_kinds", ()))

    def to_src(p):              # FM4 model space -> the source's car space
        return (p[0], p[1] - src.dy, -(p[2] - src.dz))

    def to_fm4(p):
        return (p[0], p[1] + src.dy, -p[2] + src.dz)
    # 1. the fit: every outside file's points moved by the field (lamp units by their own translation)
    f = np.load(d / "field.npz")
    lo, step, D = f["lo"].astype(float), float(f["step"]), f["D"].astype(np.float32)
    groups = json.loads((d / "lamps.json").read_text(encoding="utf-8"))["groups"]
    lamp_of = {}
    for g in groups:
        for p_ in g["parts"]:
            lamp_of.setdefault(p_.lower(), {})[-1 if g["side"].startswith("left") else 1] = np.array(g["translate"])

    def field(P):
        F_ = (P - lo) / step
        i = np.floor(F_).astype(int)
        out = np.zeros_like(P)
        ok = ((i >= 0) & (i < np.array(D.shape[:3]) - 1)).all(1)
        i, a = i[ok], F_[ok] - i[ok]
        acc = np.zeros((len(i), 3))
        for dx in (0, 1):
            for dy in (0, 1):
                for dz in (0, 1):
                    w = (a[:, 0] if dx else 1 - a[:, 0]) * (a[:, 1] if dy else 1 - a[:, 1]) * (a[:, 2] if dz else 1 - a[:, 2])
                    acc += w[:, None] * D[i[:, 0] + dx, i[:, 1] + dy, i[:, 2] + dz]
        out[ok] = acc
        return out
    moved = 0
    # "file_maps" {source file: {"matrix": [[a, b, c, tx], ...], "warp": {...}}}: a kept source file placed by its own map
    # (the source car space) instead of the field - a lamp unit fitted inside the other model's lens by a script.  A cabin
    # (interior) file stays where the source has it unless file_maps names it: the inner pane of a door glass that the
    # map moves out (glasslfint_a with glasslf_a) keeps its place against the outer pane
    fmaps = {k.lower(): v for k, v in spec.get("file_maps", {}).items()}
    for coll, base, (part, interior, meshes) in [(c_, b_, v_) for c_ in (src.files, src.kits) for b_, v_ in c_.items()]:
        # a parts_from file is already where its map puts it (another car's tail lamp fitted inside the new lens)
        if (interior and base not in fmaps) or base in getattr(src, "from_files", ()):
            continue
        new_meshes = []
        for name, lv, tris in meshes:
            if not tris:
                new_meshes.append((name, lv, tris))
                continue
            P = np.array([to_src(p) for t in tris for p in t.p])
            if base in fmaps:
                M = np.array(fmaps[base]["matrix"], float)
                Q = P @ M[:, :3].T + M[:, 3]
                if fmaps[base].get("warp"):
                    Q = np.array([warp_point(tuple(q), fmaps[base]["warp"]) for q in Q])
                dP = Q - P
            elif base in lamp_of:
                dP = np.array([lamp_of[base].get(-1 if p[0] < 0 else 1, (0.0, 0.0, 0.0)) for p in P])
            else:
                dP = field(P)
            out = []
            for k, t in enumerate(tris):
                q = tuple(to_fm4(tuple(P[3 * k + c] + dP[3 * k + c])) for c in range(3))
                g = Tri(q, t.src, t.ao)
                g.uv, g.uv0, g.uv1, g.liv, g.dmg, g.mat, g.swatch = t.uv, t.uv0, t.uv1, t.liv, t.dmg, t.mat, t.swatch
                out.append(g)
            moved += len(out)
            new_meshes.append((name, lv, out))
        for lvl in "012345":
            group = [t for _, lv, ts in new_meshes if lvl in lv for t in ts]
            own = [t for _, lv, ts in new_meshes if lv and min(lv) == lvl for t in ts]
            if own:
                smooth_normals_subset(group, own, src.angle_normals)
        coll[base] = (part, interior, new_meshes)
    # 2. the transfer sources (LOD0, after the fit), then the source's outside files not kept dropped
    src_paint, src_all, src_part = [], [], []
    part_files = {b.lower() for b in spec["part_files"]}
    for base, (part, interior, meshes) in src.files.items():
        if interior:
            continue
        for _, lv, tris in meshes:
            if "0" not in lv:
                continue
            for t in tris:
                if t.fn is None:
                    continue
                src_all.append(t)
                if t.src.family == "paint" and t.liv:
                    src_paint.append(t)
                if base in part_files:
                    src_part.append((t, part))
    mats = {}
    for kind, cfg in spec["classes"].items():
        files = cfg["file"] if isinstance(cfg["file"], list) else [cfg["file"]]
        names = cfg["material"] if isinstance(cfg["material"], list) else [cfg["material"]] * len(files)
        got = []
        for b, mn in zip(files, names):
            m = next((t.src for _, lv, ts in src.files.get(b.lower(), (None, None, []))[2] for t in ts
                      if t.src.name.lower() == mn.lower()), None)
            if m is None:
                raise ConvError(f"registry exterior_replace {kind}: no material {mn} in {b}")
            got.append((m, src.files[b.lower()][0]))
        mats[kind] = got
    # registry "normal_from" {"files": [source files], "materials": [...], "within_mm": d, "blend_mm": b, "max_angle_deg": a}:
    # the new faces' shading normals taken from these source surfaces (after the fit) where a corner lies within d of
    # them, blended to its own over b more, where the two agree within a - the other model's coarse, wavy door shaded as
    # FM2023's door (its shape and outline unchanged)
    nf = spec.get("normal_from")
    nf_tris = []
    if nf:
        nf_mats = {n.lower() for n in nf["materials"]}
        for b_ in nf["files"]:
            for _, lv, ts in src.files.get(b_.lower(), (None, None, []))[2]:
                if "0" in lv:
                    nf_tris += [t for t in ts if t.src.name.lower() in nf_mats and t.fn is not None and t.n]
        if not nf_tris:
            raise ConvError(f"registry exterior_replace normal_from: no faces in {nf['files']}")
    dropped = []
    for base in list(src.files):
        part, interior, meshes = src.files[base]
        if interior or base in keep:
            continue
        kept = [(n, lv, [t for t in ts if t.src.name.lower() in keep_mats]) for n, lv, ts in meshes]
        kept = [x for x in kept if x[2]]
        dropped.append(base)
        if kept:
            src.files[base] = (part, interior, kept)
        else:
            del src.files[base]
    # registry "drop_materials" {file: [materials]}: parts of kept source files left out (the RS door jambs' rubber
    # seals, which reach into the other model's door shut lines as a black band; FM4's doors never open)
    for base, names in spec.get("drop_materials", {}).items():
        if base.lower() in src.files:
            part, interior, meshes = src.files[base.lower()]
            low = {n.lower() for n in names}
            meshes = [(n, lv, [t for t in ts if t.src.name.lower() not in low]) for n, lv, ts in meshes]
            src.files[base.lower()] = (part, interior, meshes)
    # registry "drop_boxes" [{"files": [...], "box": [x0, y0, z0, x1, y1, z1]}]: faces of kept source files whose centre
    # lies in the box (the source's car space, after the fit) left out - a port: the source's engine-lid liner's and
    # bay's lower rear edge, a black bar across the inboard top of the RS lamps in the 2014 body's taller openings
    for db in spec.get("drop_boxes", ()):
        lo_, hi_ = db["box"][:3], db["box"][3:]
        for base in db["files"]:
            if base.lower() not in src.files:
                raise ConvError(f"registry exterior_replace drop_boxes: no kept file {base}")
            part, interior, meshes = src.files[base.lower()]
            kept_ = []
            for n, lv, ts in meshes:
                keep_ = [t for t in ts if not all(lo_[k] <= c <= hi_[k] for k, c in enumerate(to_src(t.centroid())))]
                if "0" in lv:
                    stats_drop = report.get("drop_boxes faces left out (LOD0)", 0)
                    report["drop_boxes faces left out (LOD0)"] = stats_drop + len(ts) - len(keep_)
                kept_.append((n, lv, keep_))
            src.files[base.lower()] = (part, interior, kept_)
    near_all = _ExtNearest(src_all)
    near_paint = _ExtNearest(src_paint)
    near_part = _ExtNearest([t for t, _ in src_part])
    part_list = [p for _, p in src_part]
    # livery islands of the source paint: triangles joined where they share a corner's position and livery UV
    parent = list(range(len(src_paint)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    seen = {}
    for i, t in enumerate(src_paint):
        for p, q in zip(t.p, t.liv):
            k = (_key(p), round(q[0] * 1e4), round(q[1] * 1e4))
            if k in seen:
                ra, rb = find(seen[k]), find(i)
                if ra != rb:
                    parent[rb] = ra
            else:
                seen[k] = i
    island = [find(i) for i in range(len(src_paint))]
    grille_density = None
    for t in src_all:
        if t.src.family == "grille" and t.uv0 and t.area > 1e-6:
            du = math.dist(t.uv0[0], t.uv0[1])
            dp = math.dist(t.p[0], t.p[1])
            if dp > 1e-4:
                grille_density = du / dp
                break
    uv0_kind = spec.get("uv0", {})
    uv0_density = spec.get("uv0_density", {})      # {kind: box-mapped repeats per metre} in place of the source grille's
    paint_cen = np.array([t.centroid() for t in src_paint]) if src_paint else np.zeros((0, 3))
    counts, stats = Counter(), Counter()
    added = defaultdict(lambda: defaultdict(list))        # FM4 part -> level -> [Tri]
    whole = defaultdict(list)       # level -> the new faces as the other model has them (before the island cuts)
    kids = []                       # (new face, its whole face)
    far_by_part = Counter()         # LOD0 paint faces apart from the source's paint, by FM4 part
    capped = []                     # (new face, its AO cap: seam_ring "ao")
    lens_ref = _ext_lens_ref(src, spec["lens_layout"], spec.get("file_maps")) if spec.get("lens_layout") else None
    graft_ref = _ext_graft_ref(src, spec["recess_graft"]) if spec.get("recess_graft") else None
    for lvl in range(6):
        z = np.load(d / f"lod{lvl}.npz")
        kinds = [str(k) for k in z["kinds"]]
        P = z["P"].astype(float)
        K = z["K"]
        piece = z["piece"]
        P, K, piece, ao_cap = _ext_panel_edits(spec, P, K, piece, kinds, lvl, stats, lens_ref, graft_ref)
        Pf = np.array([[to_fm4(tuple(p)) for p in t] for t in P])     # FM4 space, source order
        # the FM4 part: the nearest part-file face's, per face; small pieces as one
        cen = Pf.mean(1)
        pi, _, pd = near_part.query(cen)
        parts = np.array([part_list[i] if i >= 0 else "body" for i in pi], object)
        for pc in np.unique(piece):
            m = piece == pc
            if m.sum() < EXT_PIECE_MAJORITY:
                parts[m] = Counter(parts[m].tolist()).most_common(1)[0][0]
        # the nearest outside face of every corner (FM4 winding: source corners 0, 2, 1) and, for the paint, the nearest
        # livery face of every corner and centre, at once
        Pc = Pf[:, [0, 2, 1]].reshape(-1, 3)
        ai, aw, _ = near_all.query(Pc)
        is_paint = np.array([kinds[k] == "paint" for k in K])
        pi_c = np.full(len(Pc), -1)
        pi_m = np.full(len(Pf), -1)
        pd_m = np.full(len(Pf), np.inf)
        if is_paint.any():
            sel = np.repeat(is_paint, 3)
            pi_c[sel] = near_paint.query(Pc[sel])[0]
            q_ = near_paint.query(cen[is_paint])
            pi_m[is_paint], pd_m[is_paint] = q_[0], q_[2]
        # faces left out: whole kinds, and pieces of kinds within boxes (source car space; all corners inside)
        out_box = np.zeros(len(P), bool)
        for sb in spec.get("skip_boxes", ()):
            lo_, hi_ = np.array(sb["box"][:3]), np.array(sb["box"][3:])
            kk = np.isin(K, [kinds.index(k) for k in sb["kinds"] if k in kinds])
            out_box |= kk & ((P >= lo_) & (P <= hi_)).all(axis=(1, 2))
        # registry "skip_pieces_in" [{"box": [x0, y0, z0, x1, y1, z1]}] (source car space): every piece
        # of the other model lying wholly in a box left out, whatever its kinds, at every level (the
        # the port's lid, deck, wing, end plates and uprights, where it takes the source's lid)
        for sb in spec.get("skip_pieces_in", ()):
            lo_, hi_ = np.array(sb["box"][:3]), np.array(sb["box"][3:])
            inside = ((P >= lo_) & (P <= hi_)).all(axis=(1, 2))
            for pc_ in np.unique(piece[inside]):
                m_ = piece == pc_
                if inside[m_].all():
                    out_box |= m_
                    stats[f"pieces left out (skip_pieces_in, LOD{lvl})"] += 1
        far_faces = []
        for fi in range(len(Pf)):
            kind = kinds[K[fi]]
            if kind in skip_kinds or out_box[fi]:
                stats[f"{kind} faces left out"] += 1
                continue
            cfg = spec["classes"].get(kind)
            if cfg is None:
                raise ConvError(f"registry exterior_replace: no class for kind {kind!r}")
            opts = mats[kind]
            m, fpart = opts[0] if len(opts) == 1 or cen[fi][0] < 0 else opts[1]
            part = parts[fi] if cfg.get("part") == "nearest" else fpart
            corners = tuple(tuple(Pc[3 * fi + c]) for c in range(3))
            wt = Tri(corners, m)
            if wt.fn is None:
                continue
            whole[lvl].append(wt)
            far = kind == "paint" and not pd_m[fi] <= EXT_LIVERY_FAR
            subs = [corners]
            if kind == "paint" and not far and lvl == 0 and len({island[i] for i in pi_c[3 * fi:3 * fi + 3] if i >= 0}) > 1:
                for _ in range(EXT_ISLAND_SPLITS):
                    nxt = []
                    for c3 in subs:
                        ii, _, _ = near_paint.query(c3)
                        if len({island[i] for i in ii if i >= 0}) <= 1:
                            nxt.append(c3)
                            continue
                        a_, b_, c_ = c3
                        ab = tuple((a_[k] + b_[k]) / 2 for k in range(3))
                        bc = tuple((b_[k] + c_[k]) / 2 for k in range(3))
                        ca = tuple((c_[k] + a_[k]) / 2 for k in range(3))
                        nxt += [(a_, ab, ca), (ab, b_, bc), (ca, bc, c_), (ab, bc, ca)]
                        stats["paint triangles cut at livery island edges"] += 1
                    subs = nxt
            for c3 in subs:
                t = Tri(tuple(c3), m)
                if t.fn is None:
                    continue
                kids.append((t, wt))
                # damage and AO: per corner, from the nearest outside face
                if c3 is corners:
                    ii, ww = ai[3 * fi:3 * fi + 3], aw[3 * fi:3 * fi + 3]
                else:
                    ii, ww, _ = near_all.query(list(c3))
                dm, ao = [], []
                for i, w in zip(ii, ww):
                    g = src_all[i] if i >= 0 else None
                    dm.append(tuple(sum(w[k] * (g.dmg[k][j] if g is not None and g.dmg else 0.0) for k in range(3))
                                    for j in range(3)))
                    ao.append(sum(w[k] * (g.ao[k] if g is not None and g.ao else 1.0) for k in range(3)))
                if any(c for v in dm for c in v):
                    t.dmg = tuple(dm)
                t.ao = tuple(ao)
                if kind == "paint":
                    # the livery layout from one island: the face nearest the centre, its plane's weights at each corner;
                    # faces apart from the source's paint by region afterwards (_ext_far_livery)
                    ci = [-1] if far else [pi_m[fi]] if c3 is corners else near_paint.query([t.centroid()])[0]
                    if ci[0] >= 0:
                        g = src_paint[ci[0]]
                        t.liv = tuple(tuple(sum(w[k] * g.liv[k][j] for k in range(3)) for j in range(2))
                                      for w in (_ext_plane_bary(p, g) for p in c3))
                    else:
                        far_faces.append(t)
                        if lvl == 0:
                            far_by_part[part] += 1
                elif uv0_kind.get(kind) == "grille":
                    t.uv0 = box_uv(t, uv0_density.get(kind) or grille_density or 30.0)
                if not np.isnan(ao_cap[fi]):
                    capped.append((t, float(ao_cap[fi])))
                added[part][lvl].append(t)
                counts[(kind, lvl)] += 1
        _ext_far_livery(far_faces, src_paint, paint_cen, island, stats)
        if lvl == 0 and spec.get("seal_island_cuts"):
            _ext_seal_cuts(added, kids, capped, stats)
    for e in spec.get("livery_refit", ()):
        _ext_livery_refit(added, e, to_src, stats)
    # normals: smoothed over the other model's faces as it has them (all FM4 parts together, so no shading seam where
    # its welded shell is split between parts), area-weighted; a face cut at livery island edges takes its whole
    # face's normals interpolated, so the cuts leave no mark
    for lvl, ws in whole.items():
        smooth_normals_subset(ws, ws, False, EXT_CREASE_DEG)
    # registry "smooth_normals" [{"boxes": [[x0, y0, z0, x1, y1, z1]] (source car space), "crease_deg": a, "angle": bool,
    # "levels": [...]}]: the other model's faces whose centre lies in a box smoothed again at another crease, against all
    # its faces of the level (no seam at the box's edge), before the island cuts take their normals; "angle":
    # corner-angle weights (a long sliver counts by its thin corner, not its length).  A narrower crease makes a feature
    # line a hard edge with each side smooth (a port's rear bumper crease above the side vents: long slivers
    # smoothed across its 20-30 degree fold drew a dark wedge)
    for e in spec.get("smooth_normals", ()):
        n_s = 0
        for lvl in [int(l) for l in e.get("levels", range(6))]:
            ws = whole.get(lvl, [])
            grp = [t for t in ws
                   if any(all(b[k] <= to_src(t.centroid())[k] <= b[k + 3] for k in range(3)) for b in e["boxes"])]
            if grp:
                smooth_normals_subset(ws, grp, bool(e.get("angle")), float(e.get("crease_deg", 60.0)))
                n_s += len(grp)
        stats[f"faces smoothed at {e.get('crease_deg', 60.0)} degrees (smooth_normals)"] = n_s
    for e in spec.get("crease_normals", ()):
        stats.update(_ext_crease_normals(whole.get(0, []), e, to_src))
    for t, wt in kids:
        if t.p == wt.p:
            t.n = wt.n
        else:
            t.n = [norm(tuple(sum(w[k] * wt.n[k][j] for k in range(3)) for j in range(3))) or t.fn
                   for w in (_ext_plane_bary(p, wt) for p in t.p)]
    if nf_tris:
        near_nf = _ExtNearest(nf_tris)
        within, blend = nf.get("within_mm", 6.0) / 1000, nf.get("blend_mm", 3.0) / 1000
        max_ang = float(nf.get("max_angle_deg", 35.0))
        cos_max = math.cos(math.radians(max_ang))
        # "full_angle_deg" (default: max_angle_deg, no falloff): the source's normal taken whole up to this angle from the
        # corner's own, fading out smoothly to none at max_angle_deg (a port: where its door curves into its
        # shut lines the RS skin turns elsewhere, 20-35 degrees, and its normals drew dark blotches low on the doors)
        full_ang = float(nf.get("full_angle_deg", max_ang))

        def smooth01(x):
            x = min(1.0, max(0.0, x))
            return x * x * (3.0 - 2.0 * x)
        lvls = {int(l) for l in nf.get("levels", (0, 1, 2, 3, 4, 5))}
        cand = [t for levels in added.values() for lvl, ts in levels.items() if lvl in lvls for t in ts
                if t.src.family == "paint" and t.n]
        if cand:
            ii, ww, dd = near_nf.query([p for t in cand for p in t.p])
            took = 0
            for k, t in enumerate(cand):
                ns = list(t.n)
                for c in range(3):
                    q = 3 * k + c
                    if ii[q] < 0 or dd[q] > within + blend:
                        continue
                    g = nf_tris[ii[q]]
                    n_rs = norm(tuple(sum(ww[q][m] * g.n[m][j] for m in range(3)) for j in range(3)))
                    if not n_rs or dot(n_rs, ns[c]) < cos_max:
                        continue
                    a = 1.0 if dd[q] <= within else (within + blend - dd[q]) / blend
                    if full_ang < max_ang:
                        ang = math.degrees(math.acos(max(-1.0, min(1.0, dot(n_rs, ns[c])))))
                        a = smooth01(a) * (1.0 if ang <= full_ang else smooth01((max_ang - ang) / (max_ang - full_ang)))
                        if a <= 0.0:
                            continue
                    ns[c] = norm(tuple(a * n_rs[j] + (1 - a) * ns[c][j] for j in range(3))) or ns[c]
                    took += 1
                t.n = ns
            stats["corners shaded from the source's own surface (normal_from)"] = took
    # ambient occlusion: baked against the new shape (the source's, taken by nearest face, carried its own openings'
    # shade - louvres, intakes - onto panels that have none), scaled to the source's strength where the two coincide
    # (each level against its own faces: a decimated surface lies centimetres off LOD0's, inside it in places)
    k_ao = None
    badge_files = {b["file"].lower() for b in spec.get("badges", ())}      # placed after, not occluders where they were
    for lvl in range(6):
        occluders = list(whole.get(lvl, ())) + [t for base, (part, interior, meshes) in src.files.items()
                                                if not interior and base not in badge_files
                                                for _, lv, ts in meshes if str(lvl) in lv for t in ts]
        new_tris = [t for levels in added.values() for t in levels.get(lvl, ())]
        k_ao = _ext_bake_ao(new_tris, occluders, near_all, src_all, stats, k_ao)
    for t, cap in capped:
        t.ao = tuple(min(v, cap) for v in t.ao)
    if capped:
        stats["seam faces shaded (AO capped)"] = len(capped)
    # the source's emblems moved onto the new shape (registry "badges"), after the panels' normals and AO
    _ext_place_badges(src, spec, added, to_fm4, stats)
    _ext_raised_badges(src, spec, added, to_fm4, stats)
    # mirror glass: its UV0 over each mirror's glass, 0..1 across x and y
    for part, levels in added.items():
        for lvl, tris in levels.items():
            mg = [t for t in tris if t.src.family == "mirror"]
            if mg:
                xs = [p[0] for t in mg for p in t.p]
                ys = [p[1] for t in mg for p in t.p]
                x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
                for t in mg:
                    t.uv0 = tuple(((p[0] - x0) / max(1e-6, x1 - x0), 1 - (p[1] - y0) / max(1e-6, y1 - y0)) for p in t.p)
    new_files = []
    for part, levels in added.items():
        base = f"exterior_{part.lower()}"
        meshes = [(f"exterior_lod{lvl}", frozenset({str(lvl)}), tris) for lvl, tris in sorted(levels.items())]
        src.files[base] = (part, False, meshes)
        new_files.append(base)
        for kind, cfg in spec["classes"].items():
            if cfg.get("fm4"):
                for m, _ in mats[kind]:
                    src.material_overrides[(base, m.name.lower())] = (cfg["fm4"][0], tuple(cfg["fm4"][1]))
    per_lvl = Counter()
    for (kind, lvl), n in counts.items():
        per_lvl[lvl] += n
    report["exterior replaced"] = (
        f"{d}: {moved} source triangles fitted (field, lamp groups); dropped {len(dropped)} outside files "
        f"({', '.join(sorted(dropped))}; their {', '.join(sorted(keep_mats))} meshes kept); new triangles per level "
        + ", ".join(f"LOD{l} {n}" for l, n in sorted(per_lvl.items())) + "; by FM4 part " +
        ", ".join(f"{p} {sum(len(t) for t in lv.values())}" for p, lv in sorted(added.items())) +
        ("; " + ", ".join(f"{k} {v}" for k, v in stats.items()) if stats else "") +
        ("; LOD0 paint apart from the source's by FM4 part " + ", ".join(f"{p} {n}" for p, n in sorted(far_by_part.items()))
         if far_by_part else ""))
    return new_files


def add_kits(src, pieces, kits, report):
    """FM2023's visual upgrades as FM4 kit parts (registry "kits"; FM4 draws the part named by the selected
    upgrade row's PartsString and hides the other variants - fm4upgrades.py).  Per kit slot entry:
      keep_stock  the variant part starts as a copy of the stock part (bumperFa -> bumperFb): FM2023's kit files
                  are add-ons drawn over the stock part (the NSX's race / wide front pieces are a splitter and
                  flares, 1-4k triangles beside the stock bumper's 13k), while FM4 hides the stock part when a
                  variant is fitted (FM4's own race bumpers are whole bumpers: R8 27,627 / 30,040 indices);
      replace     {stock file: kit file}: a whole panel the kit replaces (the NSX's body_wide, the rear quarters
                  widened): the triangles both files share stay in their stock part, the stock file's own go
                  into the slot's stock part (skirtLa / skirtRa), the kit file's own into the variant;
      add         FM2023 kit files (an optional [material] / [!material] picks meshes by material name);
    a "skirtLb,skirtRb" pair splits by side (x < 0 left, as skirtl_a).  Returns the added LOD0 triangles
    [(FM4 part, Tri, material, swatch)] for the cockpit file's eye-facing copies."""
    # a wing split into moving pieces (registry moving_parts): a kit copies them all
    stock_part = {"front_bumper": ["bumperFa"], "rear_bumper": ["bumperRa"], "side_skirt": ["skirtLa", "skirtRa"],
                  "rear_wing": ["winga"] + sorted({k[0] for k in pieces.lists if k[0].startswith("winga_")}),
                  "hood": ["hooda"], "roll_cage": []}
    added_lod0 = []
    counts = Counter()

    def side(names, t):
        return names[0] if len(names) == 1 or t.centroid()[0] < 0 else names[1]

    def put(part, mat, sw, key, levels, t):
        pieces.add(part, mat, sw, key, levels, t)
        counts[part] += 1
        if 0 in levels:
            added_lod0.append((part, t, mat, sw))
    for k, names in kit_parts_of(kits):
        slot = k.get("slot", "roll_cage")
        stocks = stock_part[slot]
        if k.get("keep_stock"):
            for key, (levels, tris) in list(pieces.lists.items()):
                if key[0] in stocks and tris:
                    dst = names[stocks.index(key[0])] if len(names) == len(stocks) else names[0]
                    pieces.lists[(dst,) + key[1:]] = [set(levels), list(tris)]
                    counts[dst + " (stock copy)"] += len(tris)
        # add_stock: copies of some stock files' triangles in the variant
        # (the 2015 Cayman GTS's engine-lid lettering lives in the stock
        # wing part, winga, so FM4 hides it with every wing kit; FM2023
        # hides it only with its GT wing, so the other wing keeps a copy)
        for base in k.get("add_stock", []):
            for key, (levels, tris) in list(pieces.lists.items()):
                if isinstance(key[3], tuple) and key[3][0] == base.lower() and tris:
                    pieces.lists[(names[0],) + key[1:3] + (key[3] + ("copy",),)] = [set(levels), list(tris)]
                    counts[f"{names[0]} (copy of {base})"] += len(tris)
        if k.get("reshape"):
            kit_reshape(pieces, stocks, names[0], k["reshape"], put, report)
        for a, b in (k.get("replace") or {}).items():
            a, b = a.lower(), b.lower()
            wide = {}
            for _, lv, tris in src.kits[b][2]:
                for l in lv:
                    wide.setdefault(int(l), set()).update(_tri_key(t) for t in tris)
            moved = common = 0
            for key, (levels, tris) in list(pieces.lists.items()):
                if not (isinstance(key[3], tuple) and key[3][0] == a):
                    continue
                theirs = set().union(*(wide.get(l, set()) for l in levels))
                keep = [t for t in tris if _tri_key(t) in theirs]
                own = [t for t in tris if _tri_key(t) not in theirs]
                pieces.lists[key][1] = keep
                common += len(keep)
                for t in own:
                    pieces.add(side(stocks, t), key[1], key[2], key[3] + ("own",), levels, t)
                moved += len(own)
            mine = set().union(*(set(_tri_key(t) for t in tris) for (_, _, _, kk), (lv, tris) in pieces.lists.items()
                                 if isinstance(kk, tuple) and kk[0] == a))
            n_kit = 0
            for mi, (_, lv, tris) in enumerate(src.kits[b][2]):
                levels = sorted(int(l) for l in lv)
                for t in tris:
                    if _tri_key(t) in mine:
                        continue
                    for group in ([l for l in levels if l == 0], [l for l in levels if l > 0]):
                        if group:
                            got = fm4_material(t.src, side(names, t), group[0], False)
                            if got:
                                put(side(names, t), got[0], got[1], (b, mi), group, t)
                    n_kit += 1
            report[f"kit {'/'.join(names)}: {b} over {a}"] = (f"{common} triangles shared stay in the stock part, "
                                                             f"{moved} of {a}'s own -> {'/'.join(stocks)}, "
                                                             f"{n_kit} of {b}'s own -> {'/'.join(names)}")
        for spec in k.get("add", []):
            m = re.match(r"([\w]+)(?:\[(!?)(\w+)\])?$", spec)
            base, neg, matf = m.group(1).lower(), m.group(2), (m.group(3) or "").lower()
            _, interior, meshes = src.kits[base]
            for mi, (_, lv, tris) in enumerate(meshes):
                levels = sorted(int(l) for l in lv)
                for t in tris:
                    if matf and ((matf in t.src.name.lower()) == bool(neg)):
                        continue
                    for group in ([l for l in levels if l == 0], [l for l in levels if l > 0]):
                        if group:
                            got = fm4_material(t.src, side(names, t), group[0], interior)
                            if got:
                                put(side(names, t), got[0], got[1], (base, mi, spec), group, t)
    if counts:
        report["kit parts (triangles over all LODs)"] = ", ".join(f"{k} {v}" for k, v in counts.items())
    return added_lod0


# The damaged sheets.  FM4's car pixel shader (B85EF04779ABD438, capture
# 3000) blends the body's two sheets by the damage a (the vertex shader's lattice sample, passed in o1.w) and
# damage_lod0's alpha Da:   colour = lerp(damage.rgb x Da, pristine, saturate(8 (1.125 - a - Da)))
# so Da is how early a texel shows damage (1: at the first scrape, a >= 0.125; 0: never) and the damaged colour
# is premultiplied by it.  FM4's R8 damage_lod0 over its paint: grey primer and grime (mean RGB 100-150), alpha a
# cloudy 0-0.5 with bright scrape streaks along panel edges and wheel arches (13 % of paint texels >= 224,
# 31 % < 32); its art keeps the clean picture at alpha 255.  FM2023 has no such sheet (its damage is shader work
# over shared tiling masks: _library dmg_glassshatter / glossvariation_scratchwear), so the port's damage_lod0
# is FM4's convention generated over the paint: value-noise clouds, more prone toward the charts' edges, and
# scrape streaks (seeded, the same every build); every other texel stays the clean sheet's.
DAMAGE_SEED = 176
DAMAGE_STREAK_TEXELS = 800         # paint texels per scrape streak (the R8: ~13 % of its paint texels near-white)
# The lamps' shader (6D5B3514CC0C944E) swaps lights for damagelights wherever the vertex's damage is above 0 (a
# hard switch).  FM4's R8 damagelights is its lights sheet darkened and grimed (mean luminance 41.6 / 134.6 =
# 0.31) with cracks drawn over the lenses; the port's lamps read flat swatch cells (no room for cracks), so its
# damagelights is the lights sheet at that luminance.
DAMAGE_LIGHTS = 0.31


def _newer_native():
    """newer_native (setup\\native\\fm4newer.c in FM4ever Setup's fm4native library) when it has the library,
    else None: the Python beside each call then runs, the reference (the same bytes either way)."""
    try:
        import newer_native
    except ImportError:
        return None
    return newer_native if newer_native.lib() is not None else None


def _value_noise(q, period, rng):
    """q x q value noise in 0..1 (smoothstep-bilinear over a random grid `period` texels apart, tiling)."""
    g = q // period
    grid = [rng.random() for _ in range(g * g)]
    nat = _newer_native()
    out = nat.value_noise(grid, q, period) if nat else None
    if out is None:
        return _value_noise_py(q, period, grid)
    if nat.CHECK:
        nat.check("value_noise", out, _value_noise_py(q, period, grid))
    return out


def _value_noise_py(q, period, grid):
    """_value_noise over its grid, in Python (the reference)."""
    g = q // period
    out = [0.0] * (q * q)
    for y in range(q):
        fy = y / period
        y0 = int(fy)
        ty = fy - y0
        ty = ty * ty * (3 - 2 * ty)
        r0, r1 = (y0 % g) * g, ((y0 + 1) % g) * g
        for x in range(q):
            fx = x / period
            x0 = int(fx)
            tx = fx - x0
            tx = tx * tx * (3 - 2 * tx)
            a, b = x0 % g, (x0 + 1) % g
            top = grid[r0 + a] + (grid[r0 + b] - grid[r0 + a]) * tx
            bot = grid[r1 + a] + (grid[r1 + b] - grid[r1 + a]) * tx
            out[y * q + x] = top + (bot - top) * ty
    return out


def _box_blur(img, q, r):
    """Separable box blur (radius r, edges clamped) of a q x q float image."""
    nat = _newer_native()
    out = nat.box_blur(img, q, r) if nat else None
    if out is None:
        return _box_blur_py(img, q, r)
    if nat.CHECK:
        nat.check("box_blur", out, _box_blur_py(img, q, r))
    return out


def _box_blur_py(img, q, r):
    """_box_blur in Python (the reference)."""
    tmp = [0.0] * (q * q)
    for y in range(q):
        row = img[y * q:(y + 1) * q]
        pre = [0.0]
        for v in row:
            pre.append(pre[-1] + v)
        for x in range(q):
            a, b = max(0, x - r), min(q, x + r + 1)
            tmp[y * q + x] = (pre[b] - pre[a]) / (b - a)
    out = [0.0] * (q * q)
    for x in range(q):
        pre = [0.0]
        for y in range(q):
            pre.append(pre[-1] + tmp[y * q + x])
        for y in range(q):
            a, b = max(0, y - r), min(q, y + r + 1)
            out[y * q + x] = (pre[b] - pre[a]) / (b - a)
    return out


def chart_mask(charts, q):
    """q x q coverage (1 / 0) of UV triangles (sheet UV, (u, v) x 3), each texel centre tested, plus the texels
    under the corners (slivers), grown by one texel (filtering). In C when the
    library is there (newer_native.chart_mask); _chart_mask_py the reference."""
    nat = _newer_native()
    got = nat.chart_mask(charts, q) if nat else None
    if got is None or nat.CHECK:
        ref = _chart_mask_py(charts, q)
        if got is not None:
            nat.check("chart_mask", bytes(got), bytes(ref))
        return ref
    return got


def _chart_mask_py(charts, q):
    m = bytearray(q * q)
    for tri in charts:
        pts = [(u * q - 0.5, v * q - 0.5) for u, v in tri]
        for x, y in pts:
            xi, yi = min(q - 1, max(0, int(round(x)))), min(q - 1, max(0, int(round(y))))
            m[yi * q + xi] = 1
        (ax, ay), (bx, by), (cx, cy) = pts
        den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if abs(den) < 1e-12:
            continue
        for y in range(max(0, int(math.floor(min(ay, by, cy)))), min(q - 1, int(math.ceil(max(ay, by, cy)))) + 1):
            for x in range(max(0, int(math.floor(min(ax, bx, cx)))), min(q - 1, int(math.ceil(max(ax, bx, cx)))) + 1):
                w0 = ((by - cy) * (x - cx) + (cx - bx) * (y - cy)) / den
                w1 = ((cy - ay) * (x - cx) + (ax - cx) * (y - cy)) / den
                if w0 >= 0 and w1 >= 0 and w0 + w1 <= 1:
                    m[y * q + x] = 1
    grown = bytearray(m)
    for y in range(q):
        for x in range(q):
            if m[y * q + x]:
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        if 0 <= x + dx < q and 0 <= y + dy < q:
                            grown[(y + dy) * q + x + dx] = 1
    return grown


def damage_sheet(rgba, size, report=None, charts=None, seed=DAMAGE_SEED):
    """damage_lod0's texels from the clean sheet (size x size RGBA): the PAINT texels (white, alpha 0: where FM4
    shows the car's paint) get FM4's damaged look - grey primer / grime and alpha the damage proneness: clouds
    everywhere (the paint swatch cell of the no-livery panels included); on the paint's charts (charts: their UV
    triangles; None: all the PAINT texels) more toward the charts' edges, and bright scrape streaks.  Every other
    texel is kept."""
    import random
    from array import array
    rng = random.Random(seed)
    s = size
    nat = _newer_native()
    got = nat.paint_mask(rgba, bytes(PAINT)) if nat else None
    if got is None or nat.CHECK:
        px = array("I")
        px.frombytes(bytes(rgba))
        white = struct.unpack("<I", bytes(PAINT))[0]
        paint = bytearray(1 if v == white else 0 for v in px)
        n_paint = sum(paint)
        if got is not None:
            nat.check("paint_mask", (bytes(got[0]), got[1]), (bytes(paint), n_paint))
    else:
        paint, n_paint = got
    out = bytearray(rgba)
    if not n_paint:
        return out
    # quarter resolution: the charts, their blur (the charts' edges) and the clouds
    q, f = s // 4, 4
    if charts is None:
        cm = bytearray(q * q)
        for y in range(s):
            row = paint[y * s:(y + 1) * s]
            base = (y // f) * q
            for x in range(0, s, f):
                if row[x] or row[x + 1] or row[x + 2] or row[x + 3]:
                    cm[base + x // f] = 1
    else:
        cm = chart_mask(charts, q)
    # the edge band: ~32 texels of 2048 (~12 cm of the NSX's paint at 260 texels a metre)
    blur = _box_blur([float(v) for v in cm], q, max(1, q // 64))
    octaves = ((32, 0.45), (16, 0.3), (8, 0.15), (4, 0.1))
    layers = [_value_noise(q, max(2, period * q // 512), rng) for period, _ in octaves]
    # the fields in C when the library is there (newer_native.damage_fields); the loops below the reference
    got = nat.damage_fields(blur, cm, layers, [w for _, w in octaves]) if nat else None
    if got is None or nat.CHECK:
        edge = [min(1.0, max(0.0, (1.0 - b) * 2.0)) if c else 0.0 for b, c in zip(blur, cm)]
        noise = [0.0] * (q * q)
        for (_, wgt), layer in zip(octaves, layers):
            for i, v in enumerate(layer):
                noise[i] += wgt * v
        al_q = [min(0.95, max(0.0, 0.9 * (nz - 0.3) + 0.6 * e)) for nz, e in zip(noise, edge)]
        grey_q = [min(170.0, max(60.0, 120.0 + 70.0 * (nz - 0.5) - 25.0 * e)) for nz, e in zip(noise, edge)]
        if got is not None:
            nat.check("damage_fields", [g.tolist() for g in got], [edge, al_q, grey_q])
    else:
        edge, al_q, grey_q = got
    alpha = bytearray(s * s)
    if nat:
        want = (bytearray(out), bytearray(alpha)) if nat.CHECK else None
        done = nat.damage_texels(paint, s, f, grey_q, al_q, out, alpha)
        if done and want:
            _damage_texels_py(paint, s, f, grey_q, al_q, *want)
            nat.check("damage_texels", (bytes(out), bytes(alpha)), (bytes(want[0]), bytes(want[1])))
    if not nat or not done:
        _damage_texels_py(paint, s, f, grey_q, al_q, out, alpha)
    # scrape streaks on the charts: mostly along U (the R8's lie along its charts), started more often near the
    # edges
    n_chart = sum(cm) * f * f
    streaks = n_chart // DAMAGE_STREAK_TEXELS
    k = s / 2048.0
    for _ in range(streaks):
        for _try in range(60):
            x0, y0 = rng.randrange(s), rng.randrange(s)
            if (paint[y0 * s + x0] and cm[(y0 // f) * q + x0 // f]
                    and rng.random() < 0.3 + 0.7 * edge[(y0 // f) * q + x0 // f]):
                break
        else:
            continue
        ang = rng.uniform(-0.2, 0.2) + (math.pi if rng.random() < 0.5 else 0.0)
        if rng.random() < 0.2:
            ang = rng.uniform(0.0, 2 * math.pi)
        length = rng.uniform(12.0, 140.0) * k
        thick = 2 if rng.random() < 0.3 else 1
        metal = rng.randrange(170, 205)
        steps = max(2, int(length / 0.7))
        x, y = float(x0), float(y0)
        for st in range(steps):
            ang += rng.uniform(-0.03, 0.03)
            x += 0.7 * math.cos(ang)
            y += 0.7 * math.sin(ang)
            v = 0.72 + 0.28 * math.sin(math.pi * st / steps)
            for dt in range(thick):
                xi, yi = int(x - dt * math.sin(ang)), int(y + dt * math.cos(ang))
                if 0 <= xi < s and 0 <= yi < s and paint[yi * s + xi] and cm[(yi // f) * q + xi // f]:
                    j = yi * s + xi
                    alpha[j] = max(alpha[j], int(255 * v))
                    out[4 * j:4 * j + 3] = bytes((metal, metal, metal + 3 if metal < 252 else metal))
    hist = None
    if nat:
        want = bytearray(out) if nat.CHECK else None
        hist = nat.damage_alpha(paint, alpha, cm, s, f, out, report is not None)
        if hist is not None and want is not None:
            want_hist = _damage_alpha_py(paint, alpha, cm, s, f, want, report is not None)
            nat.check("damage_alpha", (bytes(out), hist if report is not None else True), (bytes(want), want_hist))
    if hist is None:
        hist = _damage_alpha_py(paint, alpha, cm, s, f, out, report is not None)
    if report is not None:
        n_hist = max(1, sum(hist))
        report["damage sheet"] = (f"damage_lod0 {s}: {n_paint:,} paint texels given FM4's damaged look (primer, "
                                  f"clouds; on the paint's charts, {n_chart:,} texels, edges and {streaks} scrape "
                                  f"streaks; the charts' alpha /32: " +
                                  ", ".join(f"{b}: {100 * hist[b] / n_hist:.0f} %" for b in range(8)) +
                                  f"); damagelights = lights at {DAMAGE_LIGHTS:.0%} luminance")
    return out


def _damage_texels_py(paint, s, f, grey_q, al_q, out, alpha):
    """damage_sheet's texel loop in Python (the reference): each paint texel's grey into out's RGB, its alpha into
    alpha, both bilinear from the quarter resolution."""
    q = s // f

    def lerp_q(img, x, y):
        fx, fy = min(q - 1.0, max(0.0, (x + 0.5) / f - 0.5)), min(q - 1.0, max(0.0, (y + 0.5) / f - 0.5))
        x0, y0 = int(fx), int(fy)
        x1, y1 = min(q - 1, x0 + 1), min(q - 1, y0 + 1)
        tx, ty = fx - x0, fy - y0
        top = img[y0 * q + x0] + (img[y0 * q + x1] - img[y0 * q + x0]) * tx
        bot = img[y1 * q + x0] + (img[y1 * q + x1] - img[y1 * q + x0]) * tx
        return top + (bot - top) * ty
    for y in range(s):
        o = y * s
        for x in range(s):
            if paint[o + x]:
                g = int(lerp_q(grey_q, x, y))
                i = 4 * (o + x)
                out[i], out[i + 1], out[i + 2] = g, max(0, g - 2), max(0, g - 2)
                alpha[o + x] = int(255 * lerp_q(al_q, x, y))


def _damage_alpha_py(paint, alpha, cm, s, f, out, hist=True):
    """damage_sheet's last loop in Python (the reference): each paint texel's alpha into out, and with hist the
    report's histogram, [count of paint texels on the charts with alpha // 32 (at most 7) = b for b in 0..7]."""
    q = s // f
    for j in range(s * s):
        if paint[j]:
            out[4 * j + 3] = alpha[j]
    if not hist:
        return True
    h = Counter(min(7, alpha[j] // 32) for j in range(s * s) if paint[j] and cm[(j // s // f) * q + j % s // f])
    return [h[b] for b in range(8)]


def damage_lights(rgba):
    """damagelights from a lights sheet: RGB at DAMAGE_LIGHTS, alpha kept."""
    table = bytes(int(round(v * DAMAGE_LIGHTS)) for v in range(256))
    out = bytearray(bytes(rgba).translate(table))
    out[3::4] = bytes(rgba)[3::4]
    return out


def carbon_body_sheet(atlas, src, cfg):
    """Registry colours_extra "carbon_texture" (CARBON_SHEETS): a factory colour whose body is bare carbon, as FM2023's
    carbon schemes (a carbon body, a carbon one with a tinted-carbon accent).  FM4 has no carbon paint, but a colour can
    name its own body texture (Combo_Colors.BaseTexture, as the 997 GT3 RS's nodamagegreen / orange) and the body shader
    draws that sheet's opaque texels as they are where no StripeColors row tints them: so every paint face's livery-layout
    triangle is filled with a weave in "carbon_rgb" (two tones) - "carbon_secondary_rgb" on the carPaint_secondary faces -
    over the texels the base sheet leaves clear (alpha 0: the badges baked on the paint keep theirs).  The weave is FM4's own
    carbon tile's (Shared.zip carbonFiber.xds: a 2 x 2 checker of tows, about 2.9 mm a tow at the ports' 170 repeats a metre),
    one tow a "carbon_cell" texels (default CARBON_TOW: the livery layout's texels are 2.4-4.6 mm on a body); a checker reads
    alike in every view's direction, so the layout's views meet without a seam of turned tows.  "carbon_weave": "twill" -
    a 2/2 twill instead (diagonal; its direction turns from view to view).  Returns the sheet's RGBA (the outside sheet's
    size)."""
    size = atlas.ext_size
    var = atlas.rgba(exterior=True)
    body, second = [], []
    for coll in (src.files, getattr(src, "kits", {})):
        for base, (part, interior, meshes) in coll.items():
            if interior:
                continue
            for _, lv, tris in meshes:
                for t in tris:
                    q = t.liv
                    if t.src.family == "paint" and q:
                        (second if t.src.name.lower() == "carpaint_secondary" else body).append(
                            tuple(atlas.livery_uv(*c) for c in q))
    tones = [tuple(int(v) for v in c[:3]) for c in cfg["carbon_rgb"]]
    tones2 = [tuple(int(v) for v in c[:3]) for c in (cfg.get("carbon_secondary_rgb") or cfg["carbon_rgb"])]
    tow = int(cfg.get("carbon_cell", CARBON_TOW))
    period, half = (4, 2) if cfg.get("carbon_weave") == "twill" else (2, 1)
    # a stripe_schemes car (STRIPE_LIVERY: e.g. accent strips) has its stripes opaque on the base sheet in
    # STRIPE_SCHEME_CELL grey, which every striped colour's tint lays over: a carbon colour has no tint, so its weave goes over
    # those cells too (else the strips drew grey on the carbon)
    cell = bytes(STRIPE_SCHEME_CELL) if STRIPE_LIVERY else None
    for tris, (lo, hi) in ((body, tones), (second, tones2)):
        if not tris:
            continue
        mask = bytearray(size * size * 4)
        fill_opaque(mask, size, tris, (255, 255, 255, 255), 1.0)
        lo_b, hi_b = bytes(lo) + b"\xff", bytes(hi) + b"\xff"
        for y in range(size):
            row = y * size
            ty = y // tow
            for x in range(size):
                i = (row + x) * 4
                if mask[i + 3] and (not var[i + 3] or (cell is not None and var[i:i + 4] == cell)):
                    # the checker (FM4's tile) or the 2/2 twill: the two directions' tows in the two tones
                    var[i:i + 4] = lo_b if (x // tow + ty) % period < half else hi_b
    return var


def paint_stripes_on(atlas, src, report):
    """Registry "paint_stripes" (PAINT_STRIPES, paint_stripe_tris) onto the outside sheet: Atlas.opaque in the "cell" colour,
    grown "grow" texels (default 1.0: a stripe's edge within a texel of its plan; the bilinear filter at a livery chart's
    border reads its neighbours).  Returns the sheet UV of "point" [x, z] (FM2023 plan; the topmost paint face there),
    where registry paint_band's lettering reads its colour: inside a stripe, PAINT_STRIPE_POINT_CLEAR texels clear of
    its edges."""
    cfg = PAINT_STRIPES
    faces, tri_of, level_of = [], [], []
    for coll in (src.files, getattr(src, "kits", {})):
        for base, (part, interior, meshes) in coll.items():
            if interior:
                continue
            for mi, (_, lv, tris) in enumerate(meshes):
                own_part = src.mesh_part.get((base, mi), part)
                lvl = min((int(l) for l in lv), default=0)
                for t in tris:
                    q = t.liv
                    if (t.src.family == "paint" and q and t.src.name.lower() not in STRIPE_MATERIALS and
                            abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) - (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) / 2
                            > LIVERY_POINT):
                        faces.append((t.p, tuple(atlas.livery_uv(*c) for c in q), own_part))
                        tri_of.append(t)
                        level_of.append(lvl)

    def to_src(p):
        return (p[0], p[1] - src.dy, -(p[2] - src.dz))
    tris, n = paint_stripe_tris(faces, cfg, to_src)
    if not tris:
        raise ConvError("registry paint_stripes: no paint under the stripes (parts, bands)")
    atlas.opaque.extend(tris)
    atlas.opaque_rgba = tuple(cfg["cell"][:3]) + (255,)
    atlas.opaque_grow = float(cfg.get("grow", 1.0))
    # paint of other parts whose own livery UVs lie on or beside a stripe's texels would show the stripe: a manual car's
    # right mirror (FM2023's layout packs its cap into a few texels at the roof stripe's edge, 45 texels a metre) drew in
    # the stripe colour, bumper tops beside the bonnet's.  Those faces take the plain paint cell (no livery there): each
    # face tested at its corners, edge middles and centre on the stripes' texels grown PAINT_STRIPE_OFF_GROW more (the
    # bilinear filter's reach)
    size = atlas.ext_size
    cover = bytearray(size * size * 4)
    fill_opaque(cover, size, tris, (255, 255, 255, 255), atlas.opaque_grow + PAINT_STRIPE_OFF_GROW)
    parts_l = {p.lower() for p in cfg["parts"]}
    # "stray_off": the stripes' own parts' faces that show a stripe's texels where the bake put none take the plain cell
    # too (a manual car's lid, a sliver over the rear edge, specks at the glass's foot).  {"outside_mm":
    # a face whose plan triangle stays farther than this from every band of its part (it cannot show a stripe: its texels
    # are another face's, a layout that folds over itself), "steep_boxes": [[x0, y0, z0, x1, y1, z1]] (source car space: a
    # face facing under min_up with its centre in a box - the edge's roll the bake leaves out, which the stripe would wrap
    # onto as a sliver), "plain_boxes": [[...]] (any face with its centre in a box: a corner curling under a panel's edge
    # that lies under the stripe in plan)}.  Unset, only other parts' faces
    so = cfg.get("stray_off") or {}
    out_m = float(so["outside_mm"]) / 1000 if "outside_mm" in so else None
    steep_boxes = so.get("steep_boxes", ())
    plain_boxes = so.get("plain_boxes", ())
    min_up = float(cfg.get("min_up", 0.25))
    quads = [(q, own, (min(p[0] for p in q), max(p[0] for p in q), min(p[1] for p in q), max(p[1] for p in q)))
             for q, own in (stripe_plan_quads(cfg) if out_m is not None else ())]

    def seg(p, a, b):
        ab = (b[0] - a[0], b[1] - a[1])
        ll = ab[0] * ab[0] + ab[1] * ab[1]
        s = 0.0 if ll < 1e-24 else max(0.0, min(1.0, ((p[0] - a[0]) * ab[0] + (p[1] - a[1]) * ab[1]) / ll))
        return math.hypot(p[0] - a[0] - s * ab[0], p[1] - a[1] - s * ab[1])

    def near(tri2, quad, box, m):
        """the plan triangle within m of the convex quad (or over it)."""
        if (min(p[0] for p in tri2) > box[1] + m or max(p[0] for p in tri2) < box[0] - m or
                min(p[1] for p in tri2) > box[3] + m or max(p[1] for p in tri2) < box[2] - m):
            return False
        if _clip_convex_attr(list(tri2), quad):
            return True
        return (min(seg(p, a, b) for p in tri2 for a, b in zip(quad, quad[1:] + quad[:1])) <= m or
                min(seg(p, a, b) for p in quad for a, b in zip(tri2, tri2[1:] + tri2[:1])) <= m)
    off = set()
    off_n = Counter()
    for (pts, liv, part), t in zip(faces, tri_of):
        if part.lower() in parts_l:
            if not so:
                continue
            stray = False
            if steep_boxes or plain_boxes:
                c = cross(vsub(pts[1], pts[0]), vsub(pts[2], pts[0]))
                ln = math.sqrt(dot(c, c))
                ce = to_src(tuple(sum(p[k] for p in pts) / 3 for k in range(3)))
                stray = ((ln > 1e-20 and c[1] / ln < min_up and
                          any(all(b[k] <= ce[k] <= b[k + 3] for k in range(3)) for b in steep_boxes)) or
                         any(all(b[k] <= ce[k] <= b[k + 3] for k in range(3)) for b in plain_boxes))
            if not stray and out_m is not None:
                s = [to_src(p) for p in pts]
                tri2 = _ccw([(q[0], q[2]) for q in s])
                stray = not any(near(tri2, q, bx, out_m) for q, own, bx in quads if own is None or part.lower() in own)
            if not stray:
                continue
        probe = list(liv) + [tuple((liv[i][k] + liv[(i + 1) % 3][k]) / 2 for k in range(2)) for i in range(3)] + \
            [tuple(sum(c[k] for c in liv) / 3 for k in range(2))]
        if any(cover[(min(size - 1, int(v * size)) * size + min(size - 1, int(u * size))) * 4 + 3] for u, v in probe):
            off.add(id(t))
            off_n[part] += 1
    aa_note = ""
    if cfg.get("aa"):
        # registry paint_stripes "aa" {"samples": n}: the stripes' texels as coverage (paint_stripe_coverage) in place
        # of the opaque fill grown a texel (- a saw-tooth one
        # texel row a tooth along every edge that crosses the rows at a slant)
        keep = [k for k, t in enumerate(tri_of) if id(t) not in off]
        atlas.opaque_alpha, aa_note = paint_stripe_coverage([faces[k] for k in keep], [level_of[k] for k in keep], cfg,
                                                            to_src, size, int(cfg["aa"].get("samples", 8)))
    pt = None
    if cfg.get("point"):
        px, pz = cfg["point"]
        best = None
        for pts, liv, part in faces:
            if part.lower() not in {p.lower() for p in cfg["parts"]}:
                continue
            s = [to_src(p) for p in pts]
            d = (s[1][0] - s[0][0]) * (s[2][2] - s[0][2]) - (s[2][0] - s[0][0]) * (s[1][2] - s[0][2])
            if abs(d) < 1e-14:
                continue
            w1 = ((px - s[0][0]) * (s[2][2] - s[0][2]) - (s[2][0] - s[0][0]) * (pz - s[0][2])) / d
            w2 = ((s[1][0] - s[0][0]) * (pz - s[0][2]) - (px - s[0][0]) * (s[1][2] - s[0][2])) / d
            w0 = 1.0 - w1 - w2
            if min(w0, w1, w2) < 0:
                continue
            y = w0 * s[0][1] + w1 * s[1][1] + w2 * s[2][1]
            if best is None or y > best[0]:
                best = (y, tuple(w0 * liv[0][k] + w1 * liv[1][k] + w2 * liv[2][k] for k in range(2)))
        if best is None:
            raise ConvError(f"registry paint_stripes point {cfg['point']}: no paint face of {cfg['parts']} there")
        pt = best[1]
        # clear of the stripe's edge: every texel centre within PAINT_STRIPE_POINT_CLEAR of the point inside a stripe
        # triangle (the lettering reads it through mipmaps)
        size = atlas.ext_size
        r = PAINT_STRIPE_POINT_CLEAR

        def inside(u, v):
            for a, b, c in tris:
                d = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])
                if abs(d) < 1e-18:
                    continue
                w1 = ((u - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (v - a[1])) / d
                w2 = ((b[0] - a[0]) * (v - a[1]) - (u - a[0]) * (b[1] - a[1])) / d
                if w1 >= 0 and w2 >= 0 and w1 + w2 <= 1:
                    return True
            return False
        far = [(pt[0] + dx / size, pt[1] + dy / size) for dx in (-r, 0, r) for dy in (-r, 0, r)]
        if not all(inside(u, v) for u, v in far):
            raise ConvError(f"registry paint_stripes point {cfg['point']}: not {r} texels inside a stripe")
    report["paint stripes"] = (f"{len(tris)} UV triangles opaque on the outside sheet (cell {cfg['cell']}, " +
                               ("their edges as coverage" if aa_note else f"grown {atlas.opaque_grow} texels") +
                               ") from the paint faces under the stripes: " +
                               ", ".join(f"{p} {v}" for p, v in sorted(n.items())) +
                               (f"; the band's lettering reads UV ({pt[0]:.5f}, {pt[1]:.5f}) at {cfg['point']}" if pt else "")
                               + (("; other parts' paint (and, stray_off, the stripes' parts' faces showing a stripe the bake put none on) "
                                   "over a stripe's texels on the plain paint cell: " if so else
                                   "; other parts' paint over a stripe's texels on the plain paint cell: ") +
                                  ", ".join(f"{p} {v}" for p, v in sorted(off_n.items())) if off_n else "")
                               + aa_note)
    return pt, off


def paint_stripe_coverage(faces, levels, cfg, to_src, size, samples=8):
    """Registry paint_stripes "aa": the stripes on the outside sheet (size square) as coverage alpha, as FM4's own striped
    bodies draw them (the 2010 Shelby GT500's stripe edges ramp 0 / 67 / 188 / 255 over two texels; FM4's bilinear filter
    then draws a straight, smooth edge).  faces: the outside paint the stripes may lie on (paint_stripes_on's, without the
    faces moved to the plain cell), levels: each face's LOD.  Per LOD, texels sampled samples x samples: S = under a
    stripe piece (paint_stripe_tris of that LOD's faces), C = under any of its paint faces; a texel's alpha is S / C (the
    share of the surface it carries that is stripe, so a chart's border texel half off the chart is still whole) from the
    first LOD whose faces reach it (LOD0's edges, the ones seen close up); texels no chart reaches take their neighbours'
    largest alpha, 2 rings (the bilinear filter and the first mip at a chart's border read them).  Returns ((texel
    indices, alphas 1..255), a report note)."""
    import numpy as np
    K = samples
    by_level = defaultdict(list)
    for f, lv in zip(faces, levels):
        by_level[lv].append(f)
    alpha = np.zeros((size, size), np.float32)
    owned = np.zeros((size, size), bool)              # a chart of an earlier (finer) LOD carries the texel
    any_chart = np.zeros((size, size), bool)

    def raster(tris, mask, region, r0, c0):
        """tris (UV, 0..1) set in the K-times subsample mask of the window whose top-left texel is (r0, c0) (sub-sample
        centres), each triangle only where it meets the window's region (bounding boxes against its summed-area table)."""
        h, w = region.shape
        sat = np.pad(region.astype(np.int32).cumsum(0).cumsum(1), ((1, 0), (1, 0)))
        for q in tris:
            us = [c[0] * size - c0 for c in q]
            vs = [c[1] * size - r0 for c in q]
            tx0, tx1 = max(0, int(math.floor(min(us)))), min(w - 1, int(max(us)))
            ty0, ty1 = max(0, int(math.floor(min(vs)))), min(h - 1, int(max(vs)))
            if tx1 < tx0 or ty1 < ty0:
                continue
            if sat[ty1 + 1, tx1 + 1] - sat[ty0, tx1 + 1] - sat[ty1 + 1, tx0] + sat[ty0, tx0] == 0:
                continue
            sx0, sx1 = tx0 * K, (tx1 + 1) * K
            sy0, sy1 = ty0 * K, (ty1 + 1) * K
            px = (np.arange(sx0, sx1) + 0.5) / K
            py = (np.arange(sy0, sy1) + 0.5) / K
            X, Y = np.meshgrid(px, py)
            (ax, ay), (bx, by), (cx, cy) = zip(us, vs)
            e0 = (bx - ax) * (Y - ay) - (by - ay) * (X - ax)
            e1 = (cx - bx) * (Y - by) - (cy - by) * (X - bx)
            e2 = (ax - cx) * (Y - cy) - (ay - cy) * (X - cx)
            ins = ((e0 >= 0) & (e1 >= 0) & (e2 >= 0)) | ((e0 <= 0) & (e1 <= 0) & (e2 <= 0))
            mask[sy0:sy1, sx0:sx1] |= ins
    notes = []
    for lv in sorted(by_level):
        fl = by_level[lv]
        stris, _ = paint_stripe_tris(fl, cfg, to_src)
        if not stris:
            continue
        # the texels the stripes touch, grown 3 (the charts are rasterised only there)
        near = np.zeros((size, size), bool)
        for q in stris:
            us = [c[0] * size for c in q]
            vs = [c[1] * size for c in q]
            near[max(0, int(min(vs)) - 3):min(size, int(max(vs)) + 4), max(0, int(min(us)) - 3):min(size, int(max(us)) + 4)] = True
        # tiles of PAINT_STRIPE_AA_TILE texels (the sub-sample masks stay small), each triangle listed in the tiles its box
        # meets
        T = PAINT_STRIPE_AA_TILE
        nt = -(-size // T)
        buckets_s, buckets_c = defaultdict(list), defaultdict(list)
        for tris_, bk in ((stris, buckets_s), ([f[1] for f in fl], buckets_c)):
            for q in tris_:
                us = [c[0] * size for c in q]
                vs = [c[1] * size for c in q]
                for ty in range(max(0, int(min(vs)) // T), min(nt - 1, int(max(vs)) // T) + 1):
                    for tx in range(max(0, int(min(us)) // T), min(nt - 1, int(max(us)) // T) + 1):
                        bk[(ty, tx)].append(q)
        for (ty, tx) in sorted(buckets_s):
            r0, c0 = ty * T, tx * T
            r1, c1 = min(size, r0 + T), min(size, c0 + T)
            sub = (slice(r0, r1), slice(c0, c1))
            if not near[sub].any():
                continue
            h, w = r1 - r0, c1 - c0
            S = np.zeros((h * K, w * K), bool)
            C = np.zeros_like(S)
            raster(buckets_s[(ty, tx)], S, near[sub], r0, c0)
            raster(buckets_c[(ty, tx)], C, near[sub], r0, c0)
            cs = S.reshape(h, K, w, K).mean((1, 3))
            cc = C.reshape(h, K, w, K).mean((1, 3))
            here = (cc > 0.5 / (K * K)) & ~owned[sub]
            a = np.where(here, np.minimum(1.0, cs / np.maximum(cc, 1e-9)), 0.0)
            alpha[sub] = np.where(here, a, alpha[sub])
            owned[sub] |= cc > 0.5 / (K * K)
            any_chart[sub] |= cc > 0
        # a face too thin for any sub-sample still reads the texels under its centre and its corners pulled a quarter in:
        # never grown into (an other part's sliver beside a stripe read the growth: a red line on the bumper's top)
        for q in (f[1] for f in fl):
            cu, cv = sum(c[0] for c in q) / 3, sum(c[1] for c in q) / 3
            for u, v in [(cu, cv)] + [(c[0] + 0.25 * (cu - c[0]), c[1] + 0.25 * (cv - c[1])) for c in q]:
                any_chart[min(size - 1, max(0, int(v * size))), min(size - 1, max(0, int(u * size)))] = True
        notes.append(f"LOD{lv} {len(stris)}")
    # texels no chart reaches: their neighbours' largest alpha, 2 rings
    for _ in range(2):
        p = np.pad(alpha, 1)
        nb = np.max([p[1 + dy:size + 1 + dy, 1 + dx:size + 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)], axis=0)
        grow = ~any_chart & (nb > alpha)
        alpha = np.where(grow, nb, alpha)
        any_chart |= grow
    a8 = np.rint(alpha * 255).astype(np.int32).ravel()
    idx = np.flatnonzero(a8 > 0)
    vals = a8[idx]
    part = int(((vals > 0) & (vals < 255)).sum())
    note = (f"; edges as coverage (aa, {K} x {K} samples a texel; {len(idx):,} texels, {part:,} of them partial; stripe "
            f"pieces per LOD: {', '.join(notes)})")
    return (idx.tolist(), vals.tolist()), note


PAINT_STRIPE_AA_TILE = 128       # texels a side of paint_stripe_coverage's tiles
PAINT_STRIPE_POINT_CLEAR = 12    # texels of the outside sheet: the lettering's point inside its stripe (mip level 3 still flat)
PAINT_STRIPE_OFF_GROW = 1.5      # texels past the stripes' fill within which other parts' paint leaves the livery layout


def _cover_probe_py(tris, size, cover):
    """build_models' stripe_schemes off_shared test in Python (the reference; newer_native.cover_probe): per face (its
    livery UVs, 0..1) 1 when a corner, an edge's middle or the centre lies on a texel of cover whose alpha is not 0."""
    out = bytearray(len(tris))
    for j, liv in enumerate(tris):
        probe = list(liv) + [tuple((liv[i][k] + liv[(i + 1) % 3][k]) / 2 for k in range(2)) for i in range(3)] + \
            [tuple(sum(c[k] for c in liv) / 3 for k in range(2))]
        if any(0.0 <= u < 1.0 and 0.0 <= v < 1.0 and cover[(int(v * size) * size + int(u * size)) * 4 + 3]
               for u, v in probe):
            out[j] = 1
    return bytes(out)


# Backfire flames.  FM4 fires a flame at every 0x8C-byte point record of the
# LOD1-5 body model (the backfire update, sub_82378588, walks them all) out of the face of the car model's box nearest the
# point, left side, right side or rear, turned only by carattribs' BackfireYaw override; the record's rotation is not read.
# A port keeps the template's records (its donor's exhausts) unless the registry's "exhaust_points" names its own: a list of
# [x, y, z] in FM4 model space (any count; FM4's own cars carry 0, 1, 2 or 4), or "source": the source's own
# carLocator_Exhaust_<n> locators in their number order (FM2023 marks each outlet just behind its mouth).  The records'
# ids are FM4's: a lone point 3, more points 2 and the last 3 (its 4-point cars: 2, 2, 2, 3).  Registry "backfire_yaw"
# (radians): carattribs' override (backfire_direction).  Unset, nothing changes.
BACKFIRE_RECORD = 0x8C
_IDENTITY16 = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0)


def backfire_points(src, report):
    """[(x, y, z), ...] the registry's exhaust_points (FM4 model space), or None (the template's records stay)."""
    spec = src.exhaust_points
    if not spec:
        return None
    if spec == "source":
        loc = src.locators()
        named = sorted(((int(m.group(1)), k) for k in loc for m in [re.fullmatch(r"carLocator_Exhaust_(\d+)", k)] if m))
        if not named:
            raise ConvError("registry exhaust_points \"source\": the source's Locators.xml has no carLocator_Exhaust_<n>")
        points, how = [tuple(loc[k]) for _, k in named], "the source's " + ", ".join(k for _, k in named)
    else:
        if not isinstance(spec, list) or any(not isinstance(q, list) or len(q) != 3 for q in spec):
            raise ConvError("registry exhaust_points: \"source\" or a list of [x, y, z] (FM4 model space)")
        points, how = [tuple(float(v) for v in q) for q in spec], "registry exhaust_points"
    if not 1 <= len(points) <= 1000:
        raise ConvError(f"registry exhaust_points: {len(points)} points")
    report["backfire points"] = ", ".join("({:+.3f}, {:.3f}, {:.3f})".format(*q) for q in points) + f" ({how})"
    return points


def _backfire_records_py(points):
    """The LOD1-5 body model's backfire point records for points [(x, y, z), ...] (the reference; newer_native's C)."""
    out = b""
    for k, (x, y, z) in enumerate(points):
        out += struct.pack(">Ii", 0, -1) + struct.pack(">16f", *(_IDENTITY16[:12] + (x, y, z, 1.0)))
        out += struct.pack(">16f", *_IDENTITY16) + struct.pack(">I", 3 if k == len(points) - 1 else 2)
    return out


def backfire_records(points):
    nat = _newer_native()
    out = nat.backfire_records(points) if nat else None
    if out is None:
        return _backfire_records_py(points)
    if nat.CHECK:
        nat.check("backfire_records", out, _backfire_records_py(points))
    return out


def backfire_direction(ca, yaw):
    """carattribs.xml text with <General> OverrideBackireDirection 1, BackirePitch 0 and this BackfireYaw (radians;
    Turn 10's spelling, Version 3 as every FM4 car with the override)."""
    m = list(re.finditer(r"<General\b[^>]*?/?>", ca))
    if len(m) != 1:
        raise ConvError(f"registry backfire_yaw: carattribs.xml has {len(m)} <General> elements, expected 1")
    g = m[0].group(0)
    for a in ("Version", "OverrideBackireDirection", "BackirePitch", "BackfireYaw"):
        g = re.sub(rf'\s{a}="[^"]*"', "", g)
    end = "/>" if g.endswith("/>") else ">"
    g = (g[:-len(end)].rstrip().replace("<General", '<General Version="3"', 1)
         + f' OverrideBackireDirection="1" BackirePitch="0.000000" BackfireYaw="{float(yaw):.6f}"' + end)
    return ca[:m[0].start()] + g + ca[m[0].end():]


def build_models(src, template, media, eye, report, lib, donor, own_dash=True, kits=None, gauges=None):
    """{file: bytes} of the car's models and textures, plus facts for the database (lamps, steering wheel).
    gauges: the registry's analog gauges (needle_parts), else the template's cockpit records stay."""
    donor_wheel_head = donor_wheel(donor).head
    low = media.lower()
    dz = model3car.donor_files(template)
    tmpl = {k: carbin.Carbin.parse(dz[k]) for k in ("lod0", "cockpit", "lods")}
    pieces = Pieces()
    # (registry stripe_paint's materials keep their opaque cell, not the livery layout)
    outside = [t for coll in (src.files, getattr(src, "kits", {})) for _, interior, meshes in coll.values()
               if not interior for _, _, tris in meshes for t in tris if t.src.family == "paint"
               and (STRIPE_LIVERY or t.src.name.lower() not in STRIPE_MATERIALS)]
    # registry kits_keep_stock_layout: the kits' paint off the map of what is taken and off the damage sheet's charts
    keep_parts, keep_files = keep_stock_kits(kits)
    kit_paint = {id(u) for base, (_, interior, meshes) in getattr(src, "kits", {}).items() if not interior
                 and base in keep_files for _, _, tris in meshes for u in tris}
    stock_outside = [t for t in outside if id(t) not in kit_paint]
    atlas = Atlas(livery=livery_area(src, stock_outside) if any(t.liv for t in stock_outside) else None)
    mask_area = livery_area(src, []) if kit_paint and atlas.livery else None
    if PAINT_STRIPES and not atlas.livery:
        raise ConvError("registry paint_stripes: the car's paint has no livery layout to lay the stripes on")
    if atlas.livery:
        # the paint's UV0 on FM2023's livery layout (LIVERY_UVSET) where it is, so FM4's livery render draws each
        # view's vinyls onto the panels its masks describe; the no-livery parts' point stays on the paint swatch
        cell = atlas.uv(PAINT)
        n = Counter()
        band_pt, off_stripe = paint_stripes_on(atlas, src, report) if PAINT_STRIPES else (None, ())
        for t in outside:
            q = t.liv
            if t.src.name.lower() in PAINT_BAND_POINT_MATERIALS:
                t.uv = (band_pt, band_pt, band_pt)
                n["band lettering (one UV inside a stripe)"] += 1
            elif off_stripe and id(t) in off_stripe:
                t.uv = (cell, cell, cell)
                n["paint swatch (its livery UVs over a stripe)"] += 1
            elif id(t) in kit_paint and not (q and in_blocks(mask_area, q)):
                t.uv = (cell, cell, cell)
                n["paint swatch (a kit's chart outside the masks: kits_keep_stock_layout)"] += 1
            elif q and abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) -
                         (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) / 2 > LIVERY_POINT:
                t.uv = tuple(atlas.livery_uv(*c) for c in q)
                n["livery layout"] += 1
                if STRIPE_LIVERY and t.src.name.lower() in STRIPE_MATERIALS:
                    atlas.opaque.append(t.uv)
                    n["stripes (opaque on the sheet)"] += 1
            else:
                t.uv = (cell, cell, cell)
                n["paint swatch (no livery)"] += 1
        if STRIPE_OFF_SHARED and atlas.opaque:
            # registry stripe_schemes "off_shared": other paint whose livery UVs lie on the stripes' opaque
            # texels would show the stripe colour: FM2023's layout can give a fin's outer face (carPaint) the
            # same chart as its inner face (carPaint_secondary), the hypercar's front fender blades orange
            # outside as well as in the intakes. Those faces take the plain paint cell, as paint_stripes'
            # other parts: tested at corners, edge middles and centre on the opaque fill grown
            # PAINT_STRIPE_OFF_GROW more. Unset, such faces keep the livery layout, as on the cars before it
            size = atlas.ext_size
            cover = bytearray(size * size * 4)
            fill_opaque(cover, size, atlas.opaque, (255, 255, 255, 255), atlas.opaque_grow + PAINT_STRIPE_OFF_GROW)
            faces = [t for t in outside
                     if t.src.name.lower() not in STRIPE_MATERIALS and t.uv != (cell, cell, cell)]
            nat = _newer_native()
            hits = nat.cover_probe([t.uv for t in faces], size, cover) if nat else None
            if hits is None or nat.CHECK:
                ref = _cover_probe_py([t.uv for t in faces], size, cover)
                if hits is not None:
                    nat.check("cover_probe", hits, ref)
                hits = ref
            for t, hit in zip(faces, hits):
                if hit:
                    t.uv = (cell, cell, cell)
                    n["livery layout"] -= 1
                    n["paint swatch (its livery UVs on a stripe's texels: stripe_schemes off_shared)"] += 1
        report["livery"] = (f"FM2023's livery layout (TEXCOORD {LIVERY_UVSET}) as the paint's UV0, in place (the "
                            f"masks' texture space); swatch cells {atlas.cell} texels of {SHEET}, {atlas.cols} a row "
                            f"at {atlas.grid}, clear of the masks; paint triangles (all LODs, kits included): " +
                            ", ".join(f"{k} {v}" for k, v in n.items()))
    lod0_out = []                        # LOD0 outside triangles (not glass), for the floor and cockpit copies
    lod1_out = []                        # LOD1 outside triangles (glass too), for the floor and the thumbnail
    mats = Counter()
    mat_rows = {}
    # fm4_material depends only on its arguments (and the build's settings): once per material, part, level and flags
    # (the loop below asks for every triangle)
    fm4_mats = {}
    for base, (part, interior, meshes) in src.files.items():
        for mi, (mname, lv, tris) in enumerate(meshes):
            levels = sorted(int(l) for l in lv)
            own_part = src.mesh_part.get((base, mi), part)
            for t in tris:
                if (not STRIPE_OVERLAYS and STRIPE_LIVERY and not interior and t.src.family == "paint"
                        and t.src.name.lower() in STRIPE_MATERIALS):
                    # registry stripe_schemes "overlays": false - the stripe meshes only mark the sheet (Atlas.opaque, above);
                    # the panels under them, whose livery UVs map the same texels, draw the stripes in their own shading
                    continue
                # LOD0 and LOD1-5 differ only in the tail lamps' material name (FM4's tail_light_lod0)
                for group in ([l for l in levels if l == 0], [l for l in levels if l > 0]):
                    if not group:
                        continue
                    mkey = (id(t.src), part, group[0], interior, base in src.clear_marker_files)
                    if mkey in fm4_mats:
                        got = fm4_mats[mkey][1]
                    else:
                        got = fm4_material(t.src, part, group[0], interior, mkey[4])
                        fm4_mats[mkey] = (t.src, got)          # the material kept: its id stays its own
                    if got is None:
                        continue
                    got = src.material_overrides.get((base, t.src.name.lower()), got)
                    if got[0].endswith("_lod0") and group[0] > 0:
                        # an override to a lamp of FM4's LOD0 form (tail_light_lod0, reverse_light_lod0) names its
                        # lower-LOD form at LOD1-5 (tail_light), as fm4_material's own lamps
                        got = (got[0][:-len("_lod0")], got[1])
                    mat, sw = got
                    pieces.add(own_part, mat, sw, (base, mi), group, t)
                    transparent = mat.lower() in carbin.TRANSPARENT_MATERIALS
                    if group[0] == 0:
                        mats[t.src.name] += 1
                        mat_rows[t.src.name] = (t.src.family, t.src.colour, mat, sw)
                        if not interior and part not in ("glassF", "glassLF", "glassRF") and not transparent:
                            lod0_out.append((own_part, t, mat, sw))
                    if 1 in group and not interior:
                        lod1_out.append((part, t, mat, sw, transparent))
    if src.inside_faces:
        inside_face_copies(pieces, src.inside_faces, report)
    kit_lod0 = add_kits(src, pieces, kits or {}, report)
    if src.black_insides:
        black_inside_copies(pieces, report, keep_parts)
    gauge_recs = needle_parts(src, gauges, eye, pieces, report) if gauges else None
    # the digital dash's screen: its own copies (the Tris also serve LOD1-5 as a flat
    # colour). The car's own scene (own_dash) is FM2023's page on the same 1280 x 720
    # canvas, which FM4 draws over the screen's UV 0..1 like FM2023: FM2023's UVs as
    # they are; a borrowed scene gets the donor's window (dash_uv) UV1 of a
    # `digital_gauge` screen addresses the car's sheet, and the scene shows only where
    # that texel's alpha is 0: FM4's own screens point it at a dark, alpha-0 spot (the
    # R8: one spot, (5, 5, 5, 0) in its interior_lod0; the LFA: a 0.62 x 0.45 region,
    # all alpha 0). The NSX's UV1 was the cockpit's planar projection, wrapping over
    # opaque cells: the screen drew solid black (borrowed and own scene alike).
    screen_uv1 = atlas.uv(DASH_SCREEN_TEXEL)
    for key, (levels, tris) in list(pieces.lists.items()):
        if key[1] != "digital_gauge":
            continue
        copies = []
        for t in tris:
            if t.uv0 is None:
                continue
            g = Tri(t.p, t.src, t.ao)
            g.n = t.n
            g.uv = tuple(t.uv0) if own_dash else tuple(dash_uv(*q) for q in t.uv0)
            g.uv1 = (screen_uv1, screen_uv1, screen_uv1)
            copies.append(g)
        pieces.lists[key] = [levels, copies]
        report["digital dash screen"] = (f"{len(copies)} triangles, " +
                                         ("the car's own scene (FM2023's screen UVs)" if own_dash else
                                          f"{DASH_DONOR}'s scene"))
    # The mirrors: FM4 draws the rear view across a mirror's UV0, 0..1 over the glass
    # with V upward (the R8's mirrorLeft / mirrorRight / mirrorMiddle: U to +x, V bottom
    # 0 to top 1). FM2023's glass runs U the same way and V downward, the rear-view
    # mirror over V 0.205..0.779 only; so each mirror's UV0 range is stretched to 0..1
    # and V flipped. Without it the glass showed one texel of the view.
    for key, (levels, tris) in list(pieces.lists.items()):
        if key[1] not in MIRRORS:
            continue
        src_uv = [q for t in tris if t.uv0 for q in t.uv0]
        if not src_uv:
            continue
        u0, u1 = min(q[0] for q in src_uv), max(q[0] for q in src_uv)
        v0, v1 = min(q[1] for q in src_uv), max(q[1] for q in src_uv)
        copies = []
        for t in tris:
            if t.uv0 is None:
                continue
            g = Tri(t.p, t.src, t.ao)
            g.n = t.n
            g.uv = tuple(((q[0] - u0) / max(1e-6, u1 - u0), 1.0 - (q[1] - v0) / max(1e-6, v1 - v0)) for q in t.uv0)
            copies.append(g)
        pieces.lists[key] = [levels, copies]
        report[f"mirror {key[0]} {key[1]}"] = (f"{len(copies)} triangles, FM2023's UV {u0:.3f}..{u1:.3f} x "
                                              f"{v0:.3f}..{v1:.3f} -> 0..1, V flipped")
    # FM2023's interior symbols, labels and side dials as pictures in the sheet
    tex = TexCache(lib, src.zip)
    tex.got.update(src.virtual_textures)
    bake_decals(pieces, atlas, tex, report)
    # its stitching and perforation as repeating pictures, then FM4's detail-map coordinates
    bake_tiles(pieces, atlas, tex, report)
    # forged carbon onto badge2 / wood, and their pictures while the library is open (build writes them)
    src.forged = forged_parts(pieces, report) if src.forged_carbon else {}
    pics = {}
    for m4, fm in sorted(src.forged.items()):
        key = (fm.eff[PARAM_CARBON_RMAO][1], fm.eff[PARAM_CARBON_NORMAL][1])
        if key not in pics:
            pics[key] = model3car.write_xds_dxt5(forged_picture(tex, fm)[2], FORGED_SIZE)
        src.forged_files[FORGED_FILES[m4]] = pics[key]
    if src.matte_carbon:
        mc = src.matte_carbon
        woven = matte_carbon_parts(pieces, {n.lower() for n in mc["materials"]}, mc.get("repeats", WEAVE_REPEATS), report)
        if woven is not None:
            if "badge2.xds" in src.forged_files:
                raise ConvError("registry matte_carbon and forged carbon both want badge2")
            src.forged_files["badge2.xds"] = model3car.write_xds_dxt5(woven_picture(tex, woven)[2], FORGED_SIZE)
    if src.relief_keys:
        # registry relief_metals: a metal's normal-map relief on badge2 (relief_metal_parts)
        missing = sorted(src.relief_keys - src.relief_found)
        if missing:
            raise ConvError(f"registry relief_metals: no {missing} in the outside part files")
        rm = relief_metal_parts(pieces, report)
        if rm is not None:
            if "badge2.xds" in src.forged_files:
                raise ConvError("registry relief_metals and forged / matte carbon both want badge2")
            src.forged_files["badge2.xds"] = model3car.write_xds_dxt5(
                relief_metal_picture(tex, rm, float(src.relief_metals.get("tone", 1.0)),
                               float(src.relief_metals.get("relief", 1.0)))[2], FORGED_SIZE)
    tex.close()
    project_details(pieces, tmpl, report)
    if SOURCE_FIRST:
        source_lamps(pieces, report)
    # FM4's tiling grille: a box projection of each triangle at the donor's own tiling density
    density = tiling_density(tmpl["lod0"], "grille1_alpha", which="lod0")
    n_grille, n_hex, n_planar = 0, 0, 0
    n_source = Counter()        # SOURCE_FIRST: (FM2023 material, its UV factor) -> grille1 triangles on FM2023's mapping
    for (part, mat, sw, _), (levels, tris) in pieces.lists.items():
        if mat not in ("grille1_alpha", "grille2_alpha"):
            continue
        if src.grille_planar and tris and f"{part}:{tris[0].src.name}".lower() in src.grille_planar:
            # registry grille_planar: one projection for the whole mesh, across the plane of its mean normal.  Box-
            # projected triangle by triangle, a mesh sloping near 45 degrees flips between two axes from one triangle to
            # the next and the pattern breaks along a jagged seam (the V6 hybrid's rear mesh under its perforated
            # panels)
            acc = [0.0, 0.0, 0.0]
            for t in tris:
                if t.fn is not None:
                    acc = [acc[k] + t.fn[k] * t.area for k in range(3)]
            ln = math.sqrt(dot(acc, acc))
            if ln > 0:
                nrm = tuple(a / ln for a in acc)
                ax = (1.0, 0.0, 0.0) if abs(nrm[0]) < 0.9 else (0.0, 1.0, 0.0)
                u_ax = vsub(ax, tuple(nrm[k] * dot(ax, nrm) for k in range(3)))
                lu = math.sqrt(dot(u_ax, u_ax))
                u_ax = tuple(c / lu for c in u_ax)
                v_ax = cross(nrm, u_ax)
                for t in tris:
                    if t.uv is None:
                        t.uv = [(dot(p, u_ax) * density, dot(p, v_ax) * density) for p in t.p]
                        n_planar += 1
        for t in tris:
            # the honeycomb on FM2023's own grille mapping: its UV set 1 (GRILLE_UVSET, held in .uv0 here) times
            # the material's repeats per UV unit (PARAM_UV_SCALE: 6-75 on the grilles read, U and V apart
            # on the NSX's front grille, 6 x 15: wide cells), U and V swapped - both tiles hold four cells a repeat,
            # FM2023's hexagons lie on their side, FM4's grille2_alpha stand upright; so the cells keep FM2023's
            # size, shape and orientation
            rep = [t.src.eff.get(h, (None, None))[1] for h in PARAM_UV_SCALE]
            if (t.uv is None and mat == "grille2_alpha" and t.uv0 is not None
                    and all(isinstance(r, (int, float)) and r for r in rep)):
                t.uv = tuple((q[1] * rep[1], q[0] * rep[0]) for q in t.uv0)
                n_hex += 1
            elif (SOURCE_FIRST and t.uv is None and mat == "grille1_alpha" and t.uv0 is not None
                  and all(isinstance(r, (int, float)) and r for r in rep)
                  and source_grille_scale(t.src, mat) is not None):
                # SOURCE_FIRST: FM4's diamond mesh on FM2023's own grille mapping (set 1 x PARAM_UV_SCALE), scaled so a
                # diamond covers what one of FM2023's openings does (source_grille_scale); U and V as FM2023's
                k = source_grille_scale(t.src, mat)
                t.uv = tuple((q[0] * rep[0] * k, q[1] * rep[1] * k) for q in t.uv0)
                n_source[(t.src.name, round(k, 3), tuple(rep))] += 1
            elif t.uv is None and t.fn is not None:
                a = max(range(3), key=lambda k: abs(t.fn[k]))
                u_ax, v_ax = {0: (2, 1), 1: (0, 2), 2: (0, 1)}[a]
                t.uv = [(p[u_ax] * density, p[v_ax] * density) for p in t.p]
                n_grille += 1
            elif t.uv is None:
                t.uv = [(0.0, 0.0)] * 3
    report["grilles"] = (f"{n_hex} honeycomb triangles (grille2_alpha) on FM2023's own grille mapping; {n_grille} "
                         f"box-projected at {density:.2f} repeats per metre (the donor's grille1_alpha)" +
                         (f"; {n_planar} of them across their mesh's own plane (registry grille_planar)" if n_planar else "") +
                         ("; source first, grille1_alpha on FM2023's own mapping: " +
                          ", ".join(f"{n} {v} triangles (FM2023 {r[0]:g} x {r[1]:g} a set-1 unit, x {k}: "
                                    f"{FM2023_UV1_PER_M * r[0] * k:.1f} x {FM2023_UV1_PER_M * r[1] * k:.1f} FM4 tiles a metre)"
                                    for (n, k, r), v in sorted(n_source.items())) if n_source else ""))
    if src.solid_grilles or src.grille_backing:
        # registry solid_grilles: a honeycomb FM2023 draws solid (grille_solid:
        # the cells only in its normal and roughness maps) keeps FM4's cut-out
        # honeycomb in front of a black copy of itself GRILLE_BACKING behind,
        # so the cells show black, not the inside of the bumper. Registry
        # grille_backing (FM2023 part files): every grille of those files gets
        # the same black copy behind it, whatever its pattern - an intake with
        # nothing modelled behind its mesh showed the ground through it
        n_back = 0
        for (part, mat, sw, mesh), (levels, tris) in list(pieces.lists.items()):
            named = (mat.startswith("grille") and isinstance(mesh, tuple) and isinstance(mesh[0], str)
                     and mesh[0] in src.grille_backing)
            if not tris or not (named or (src.solid_grilles and mat == "grille2_alpha" and grille_solid(tris[0].src))):
                continue
            back = []
            for t in tris:
                if t.fn is None:
                    continue
                g = Tri(tuple(tuple(p[k] - t.fn[k] * GRILLE_BACKING for k in range(3)) for p in t.p), t.src, t.ao)
                g.n, g.dmg = t.n, t.dmg
                back.append(g)
            if named:
                # a grille_backing grille's outline closed: walls GRILLE_SKIRT deep straight back from its boundary edges,
                # facing both ways.  A ray through the mesh's edge at a shallow angle slipped past the backing's edge and
                # out through the open duct behind (the wheel well): "can still see air through the vent"
                edges = Counter()
                for t in tris:
                    ks = [_key(p) for p in t.p]
                    for a, b in ((0, 1), (1, 2), (2, 0)):
                        edges[tuple(sorted((ks[a], ks[b])))] += 1
                for t in tris:
                    if t.fn is None:
                        continue
                    ks = [_key(p) for p in t.p]
                    for a, b in ((0, 1), (1, 2), (2, 0)):
                        if edges[tuple(sorted((ks[a], ks[b])))] != 1:
                            continue
                        pa, pb = t.p[a], t.p[b]
                        qa = tuple(pa[k] - t.fn[k] * GRILLE_SKIRT for k in range(3))
                        qb = tuple(pb[k] - t.fn[k] * GRILLE_SKIRT for k in range(3))
                        for quad in ((pa, pb, qb), (pa, qb, qa), (pa, qb, pb), (pa, qa, qb)):
                            g = Tri(quad, t.src)
                            if g.fn is None:
                                continue
                            g.n = [g.fn] * 3
                            back.append(g)
            pieces.put(part, "black", tuple(tris[0].src.colour or (13, 13, 13))[:3] + (255,), (mesh, "backing"),
                       sorted(levels), back)
            n_back += len(back)
        report["grilles"] += f"; {n_back} solid-grille backing triangles {GRILLE_BACKING * 1000:.0f} mm behind"
    report["materials (FM2023 name: family, colour -> FM4 material, swatch; LOD0 triangles)"] = "; ".join(
        f"{k}: {fam}, {col} -> {m4}, {sw} ({mats[k]})" for k, (fam, col, m4, sw) in
        sorted(mat_rows.items(), key=lambda kv: kv[0].lower()))
    # the floor under the car (FM4's drop shadow is cast by `undercarriage`)
    fl1 = floor_tris([t for _, t, _, _, tr in lod1_out if not tr], Counter())
    if any(v[0] == "undercarriagea" for v in src.files.values()):
        fl0 = []
        report["underside"] = "the car's own (FM2023's undercarriage file), no generated floor"
    else:
        fl0 = floor_tris([t for _, t, _, _ in lod0_out], report)
        if src.floor_footprint:
            (fl0, fl1), n = floor_footprint([fl0, fl1], [t for _, t, _, _ in lod0_out])
            report["underside"] += (f"; cut to the car's outline at the floor (registry floor_footprint): {len(fl0)} / "
                                    f"{len(fl1)} triangles in {n} slices")
        if src.floor_clear:
            boxes = floor_wheel_boxes(src)
            fl0, fl1 = floor_clear_wheels(fl0, boxes), floor_clear_wheels(fl1, boxes)
            report["underside"] += (f"; each tyre's footprint cut out (registry floor_clear_wheels): {len(fl0)} / "
                                     f"{len(fl1)} triangles, boxes " + ", ".join(f"{s * x:+.3f} z {a:+.3f}..{b:+.3f}"
                                                                         for s, x, a, b in boxes))
        pieces.put("undercarriagea", "undercarriage", FLOOR, "floor0", [0], fl0)
        pieces.put("undercarriagea", "undercarriage", FLOOR, "floor1", [1, 2, 3, 4, 5], fl1)
    # what the cockpit eye sees of the outside: FM4's cockpit view draws only _cockpit.carbin,
    # so the outside panels facing the eye (fenders, bumper top, mirror bases) get copies there, inset so the
    # _lod0 copy stays in front where both files are drawn (model3car.py's rule)
    seen = []
    for part, t, mat, sw in lod0_out:
        if is_cockpit_part(part) or t.fn is None:
            continue
        c = t.centroid()
        if c[2] < eye[2] + 0.25 and c[1] > eye[1] - 0.6 and dot(t.fn, vsub(eye, c)) > 0.02:
            g = Tri(tuple(tuple(p[k] - n[k] * COCKPIT_INSET for k in range(3)) for p, n in zip(t.p, t.n)), t.src,
                    t.ao)
            g.n, g.uv, g.dmg = t.n, t.uv, t.dmg      # dents with the panel it copies (hooda has damage pools)
            seen.append((g, mat, sw))
    for g, mat, sw in seen:
        pieces.add("hooda", mat, sw, "seen", [0], g)
    report["outside triangles copied into the cockpit file (eye-facing)"] = len(seen)
    # a kit's own triangles the eye faces: copies in the cockpit file under the kit part's name, so they show
    # with the kit only (FM4's cockpit files carry kit parts by name: hood variants hoodb-hoodq / hoodPSrace on
    # 70 disc cars, cagerace on 241); the stock car's copies above stay in hooda as before
    kit_seen = Counter()
    # a kit triangle lying on a stock panel (body_wide re-cut where body_a's surface goes on) would draw over
    # the stock car's own copy in hooda, which stays: only the kit's new surfaces (flares, splitter, pins) are
    # copied
    on_stock = SurfaceIndex([t for _, t, _, _ in lod0_out])
    for part, t, mat, sw in kit_lod0:
        if is_cockpit_part(part) or t.fn is None:
            continue
        c = t.centroid()
        if c[2] < eye[2] + 0.25 and c[1] > eye[1] - 0.6 and dot(t.fn, vsub(eye, c)) > 0.02:
            if on_stock.near(c, t.fn, 0.003):
                kit_seen["(on a stock panel, not copied)"] += 1
                continue
            g = Tri(tuple(tuple(p[k] - n[k] * COCKPIT_INSET for k in range(3)) for p, n in zip(t.p, t.n)), t.src, t.ao)
            g.n, g.uv, g.dmg = t.n, t.uv, t.dmg
            pieces.add(part + COCKPIT_COPY, mat, sw, "seen", [0], g)
            kit_seen[part] += 1
    if kit_seen:
        report["kit triangles copied into the cockpit file (eye-facing)"] = dict(kit_seen)
    # the cabin shell from inside: the outer skin over the cabin turned round, dark (the roof, pillars and
    # door tops are outside parts the cockpit view does not draw)
    shell = []
    for part, t, mat, sw in lod0_out:
        if part != "body" or t.fn is None:
            continue
        c = t.centroid()
        if eye[2] - 1.3 <= c[2] <= eye[2] + 0.9 and c[1] > eye[1] - 0.35 and dot(t.fn, vsub(eye, c)) < 0:
            p = [tuple(q[k] - n[k] * SHELL_INSET for k in range(3)) for q, n in zip(t.p, t.n)]
            g = Tri((p[0], p[2], p[1]), Mat("shell"))
            g.n = [tuple(-v for v in t.n[i]) for i in (0, 2, 1)]
            shell.append(g)
    pieces.put("a_pillar", "black", interior_lift((24, 24, 26, 255)), "shell", [0], shell)
    report["cabin shell triangles (a_pillar)"] = len(shell)

    # registry defrost_wires_last_cell: the defroster wires' copper in the grid's last cell.  In part order it falls
    # mid-grid (glassR) and moves every later cell, which rewrote each file of the 2016 NSX and the 2015 Cayman GTS when
    # they got their wires after being frozen (the 2023 Lotus Emira was frozen with it mid-grid)
    if src.wires_last_cell:
        atlas.late.update(sw for (_, mat, sw, _) in pieces.lists if mat == "defrost_lines" and tuple(sw) not in atlas.cells)
    # registry paint_band: its black (a colour of its own) in the grid's last free cell, so no other cell moves (as the
    # wires above; in part order the band's `body` pieces came early and moved half the grid: the callipers' files too)
    if PAINT_BAND_BLACK and PAINT_BAND_BLACK not in atlas.cells:
        atlas.late.add(PAINT_BAND_BLACK)
    # registry kits_keep_stock_layout: the kits' own colours in the grid's last free cells, so no stock cell moves (in
    # part order bumperFrace's carbon came before the stock car's later colours and renumbered them)
    if keep_parts:
        stock_sw = {sw for (part, _, sw, _) in pieces.lists if part.replace(COCKPIT_COPY, "") not in keep_parts}
        atlas.late.update(sw for (part, _, sw, _) in pieces.lists if part.replace(COCKPIT_COPY, "") in keep_parts
                          and isinstance(sw, tuple) and len(sw) == 4 and sw not in stock_sw and sw not in atlas.cells)
    lod0_parts, cockpit_parts = [], []
    for part, subs in pieces.subsections({0}).items():
        p = make_part(part.replace(COCKPIT_COPY, ""), subs, True, report, atlas)
        (cockpit_parts if is_cockpit_part(part) or part.endswith((COCKPIT_COPY,) + NEEDLE_SUFFIXES)
         else lod0_parts).append(p)
    out = OrderedDict()
    out[f"{low}_lod0.carbin"] = model3car.make_model(tmpl["lod0"], lod0_parts, [0])
    out[f"{low}_cockpit.carbin"] = model3car.make_model(tmpl["cockpit"], cockpit_parts, [0])
    ck = out[f"{low}_cockpit.carbin"].model
    ck.block, grips_mid = driver_controls(src, pieces, ck.block, report)
    if gauge_recs is not None:
        ck.block = gauge_block(ck.block, gauge_recs)
    lod_parts = []
    for part, subs in pieces.subsections({1, 2, 3, 4, 5}).items():
        # lower-detail decals FM4 would draw as solid squares (outside_clear_decal) are left out; their swatch cell is
        # taken where make_part would have taken it, so no other cell moves
        keep = []
        for sub in subs:
            if all(getattr(t.src, "clear", False) for t in sub[3]):
                if sub[3][0].uv is None:
                    atlas.uv(sub[2])
                continue
            keep.append(sub)
        if keep:
            lod_parts.append(make_part(part, keep, False, report, atlas))
    out[f"{low}.carbin"] = model3car.make_model(tmpl["lods"], lod_parts, [1, 2, 3, 4, 5])
    points = backfire_points(src, report)
    if points:
        body = out[f"{low}.carbin"].model
        body.n1, body.recs8c = len(points), backfire_records(points)
    if grips_mid is not None:
        body = out[f"{low}.carbin"].model
        body.block = body_controls(body.block, tmpl["cockpit"].model.block, ck.block, report)
    for name, c in list(out.items()):
        data = c.to_bytes()
        probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4)
        if probs:
            raise ConvError(f"{name}: fails FM4's model checks: {probs[:3]}")
        out[name] = data
        report[f"model {name}"] = f"{len(data):,} bytes, parts " + ", ".join(p.name for p in c.model.parts)
        st = damage_stats(data)
        mags = sorted(m for _, _, ms in st.values() for m in ms)
        if st:
            report[f"damage {name}"] = (
                f"{len(st)} parts with damage pools, {sum(n for n, _, _ in st.values()):,} vertices, "
                f"{len(mags):,} dent (FM2023's morph x {DAMAGE_SCALE:g}, at most {DAMAGE_MAX * 100:g} cm)" +
                (f": offset p50 {mags[len(mags) // 2] * 100:.1f} cm, p90 {mags[int(0.9 * (len(mags) - 1))] * 100:.1f}, "
                 f"max {mags[-1] * 100:.1f}" if mags else "") + "; without a dent: " +
                (", ".join(k for k, (_, mv, _) in st.items() if not mv) or "none"))
    # brakes: FM2023's own, in the donor's file heads; the outer face x the wheel uses (the donor's)
    x0 = struct.unpack_from(">f", donor_wheel_head, 0x18)[0]
    out.update(build_brakes(src, lib, atlas, dz, media, x0, report))
    # textures: one sheet in every LOD0 sheet (any material finds its colour, whichever sheet it reads), halved
    # for LOD1-5
    img = atlas.rgba()
    report["atlas swatches"] = len(atlas.cells)
    report["atlas pictures"] = (f"{len(atlas.images)}, {sum(v[2] * v[3] for v in atlas.images.values()):,} of "
                                f"{SHEET * SHEET:,} texels" +
                                (f" (interior_lod0 {sum(v == 'interior' for v in atlas.sheet.values())}, the outside's "
                                 f"{sum(v == 'exterior' for v in atlas.sheet.values())})" if atlas.livery else ""))
    full = model3car.write_xds_dxt5(img, SHEET, report)
    if atlas.livery:
        # the outside's sheets: PAINT under the livery layout; nodamage_lod0 / damage_lod0 (which the livery render
        # draws into) at ext_size, lights_lod0 / damagelights_lod0 at SHEET, the lower LODs' at SHEET / 2
        es = atlas.ext_size
        ext = atlas.rgba(exterior=True)
        ext_big = model3car.write_xds_dxt5(ext, es, report)
        cell = atlas.uv(PAINT)
        dmg = damage_sheet(ext, es, report, charts=[t.uv for t in outside if t.uv and t.uv[0] != cell
                                                              and id(t) not in kit_paint])
        dmg_big = model3car.write_xds_dxt5(dmg, es, report)
        while es > SHEET:
            ext = model3car.downscale(ext, es)
            dmg = model3car.downscale(dmg, es)
            es //= 2
        ext_full = model3car.write_xds_dxt5(ext, SHEET, report)
        half = model3car.write_xds_dxt5(model3car.downscale(ext, SHEET), SHEET // 2, report)
        out["nodamage_lod0.xds"], out["nodamage.xds"] = ext_big, half
        if atlas.opaque and STRIPE_PLAIN_TEXTURE and STRIPE_LIVERY:
            # STRIPE_LIVERY: the plain colours' body texture, without the stripes (Combo_Colors.BaseTexture
            # STRIPE_PLAIN_TEXTURE), as FM4's own striped cars offer plain colours (the 1990 Camaro IROC-Z, the 1960
            # Corvette: nodamage_nostripe(_lod0).xds, damage.tga shared).  The stripes' tint over the body colour on one
            # texture left their edges as faint lines
            plain = atlas.rgba(exterior=True, opaque=False)
            pes = atlas.ext_size
            out["nodamage_nostripe_lod0.xds"] = model3car.write_xds_dxt5(plain, pes, report)
            while pes > SHEET:
                plain = model3car.downscale(plain, pes)
                pes //= 2
            out["nodamage_nostripe.xds"] = model3car.write_xds_dxt5(model3car.downscale(plain, SHEET), SHEET // 2, report)
            report["plain colours' body texture"] = "nodamage_nostripe(_lod0).xds: the outside sheet without the stripes"
        if PAINT_BAND_SHEETS and PAINT_BAND_BLACK:
            # registry colours_extra "band_texture" / "band_rgb": a colour's own outside sheet, the side band's black cell
            # in its band colour.
            # The cell lies outside the livery layout, so the stripe tint never reaches it; damage.tga stays shared, as on
            # FM4's own cars with a sheet per colour
            for tex, rgb in PAINT_BAND_SHEETS.items():
                var = atlas.rgba(exterior=True)
                bx, by, bw = atlas.cell_box(PAINT_BAND_BLACK, exterior=True)
                row = bytes(tuple(rgb[:3]) + (PAINT_BAND_BLACK[3],)) * bw
                for y in range(by, by + bw):
                    o = (y * atlas.ext_size + bx) * 4
                    var[o:o + bw * 4] = row
                ves = atlas.ext_size
                out[f"{tex}_lod0.xds"] = model3car.write_xds_dxt5(var, ves, report)
                while ves > SHEET:
                    var = model3car.downscale(var, ves)
                    ves //= 2
                out[f"{tex}.xds"] = model3car.write_xds_dxt5(model3car.downscale(var, SHEET), SHEET // 2, report)
            report["band colours' body textures"] = ", ".join(
                f"{tex}(_lod0).xds: the band's black cell in %02X%02X%02X" % tuple(rgb[:3]) for tex, rgb in PAINT_BAND_SHEETS.items())
        if DECAL_RECOLOUR_SHEETS:
            # registry colours_extra "decal_texture" / "decal_rgb" / "decal_pictures": a colour's own outside sheet with the
            # badges baked from those pictures in its own colour, their alpha kept (a factory script black on one colour,
            # gold on the others); Combo_Colors.BaseTexture names it, as band_texture's
            rep_ = []
            for tex, (rgb, pics, *more) in DECAL_RECOLOUR_SHEETS.items():
                keys = {k for k in atlas.images if k[0] == "decal" and atlas.sheet[k] == "exterior"
                        and any(p in str(k[1]).lower() for p in pics)}
                if not keys:
                    raise ConvError(f"registry colours_extra decal_texture {tex}: no outside picture from {sorted(pics)}")
                # colours_extra "decal_hide": the pictures left out on this colour (alpha 0); a plain colour of a
                # stripe_schemes car (no "stripe"): its sheet without the stripes, as STRIPE_PLAIN_TEXTURE's
                hide, plain, rgb2, pics2 = (more + [False, False, None, None])[:4]
                ops = [(rgb, keys, hide)]
                if pics2:
                    # with decal_hide: "decal_rgb" + "decal_rgb_pictures" recolour other pictures on the same sheet (a
                    # colour that drops the door script but keeps the tail's, in its own colour)
                    keys2 = {k for k in atlas.images if k[0] == "decal" and atlas.sheet[k] == "exterior"
                             and any(p in str(k[1]).lower() for p in pics2)} - keys
                    if not keys2:
                        raise ConvError(f"registry colours_extra decal_texture {tex}: no outside picture from "
                                        f"{sorted(pics2)} (decal_rgb_pictures)")
                    ops.append((rgb2, keys2, False))
                if pics2:
                    var = atlas.rgba(exterior=True, opaque=not plain, recolour=ops)
                elif hide or plain:
                    var = atlas.rgba(exterior=True, opaque=not plain, recolour=(rgb, keys, hide))
                else:
                    var = atlas.rgba(exterior=True, recolour=(rgb, keys))
                ves = atlas.ext_size
                out[f"{tex}_lod0.xds"] = model3car.write_xds_dxt5(var, ves, report)
                while ves > SHEET:
                    var = model3car.downscale(var, ves)
                    ves //= 2
                out[f"{tex}.xds"] = model3car.write_xds_dxt5(model3car.downscale(var, SHEET), SHEET // 2, report)
                rep_.append(f"{tex}(_lod0).xds: {len(keys)} pictures " +
                            ("left out (alpha 0)" if hide else "in %02X%02X%02X" % tuple(rgb[:3])) +
                            (f", {len(ops[1][1])} in %02X%02X%02X" % tuple(rgb2[:3]) if pics2 else "") +
                            (", without the stripes" if plain else ""))
            report["decal colours' body textures"] = ", ".join(rep_)
        for tex, cfg in CARBON_SHEETS.items():
            # registry colours_extra "carbon_texture": a bare-carbon factory colour's own body texture (carbon_body_sheet)
            var = carbon_body_sheet(atlas, src, cfg)
            ves = atlas.ext_size
            out[f"{tex}_lod0.xds"] = model3car.write_xds_dxt5(var, ves, report)
            while ves > SHEET:
                var = model3car.downscale(var, ves)
                ves //= 2
            out[f"{tex}.xds"] = model3car.write_xds_dxt5(model3car.downscale(var, SHEET), SHEET // 2, report)
            report["carbon colours' body textures"] = ", ".join(filter(None, (
                report["carbon colours' body textures"] if "carbon colours' body textures" in report else "",
                f"{tex}(_lod0).xds: the paint's livery layout in carbon " +
                "/".join("%02X%02X%02X" % tuple(c[:3]) for c in cfg["carbon_rgb"]) +
                (", the accent " + "/".join("%02X%02X%02X" % tuple(c[:3]) for c in cfg["carbon_secondary_rgb"])
                 if cfg.get("carbon_secondary_rgb") else ""))))
        out["damage_lod0.xds"] = dmg_big
        out["damage.xds"] = model3car.write_xds_dxt5(model3car.downscale(dmg, SHEET), SHEET // 2, report)
        out["lights_lod0.xds"], out["lights.xds"] = ext_full, half
        lit = ext
    else:
        half = model3car.write_xds_dxt5(model3car.downscale(img, SHEET), SHEET // 2, report)
        dmg = damage_sheet(img, SHEET, report)
        out["nodamage_lod0.xds"], out["nodamage.xds"] = full, half
        out["damage_lod0.xds"] = model3car.write_xds_dxt5(dmg, SHEET, report)
        out["damage.xds"] = model3car.write_xds_dxt5(model3car.downscale(dmg, SHEET), SHEET // 2, report)
        out["lights_lod0.xds"], out["lights.xds"] = full, half
        lit = img
    dl = damage_lights(lit)
    out["damagelights_lod0.xds"] = model3car.write_xds_dxt5(dl, SHEET, report)
    out["damagelights.xds"] = model3car.write_xds_dxt5(model3car.downscale(dl, SHEET), SHEET // 2, report)
    out["interior_lod0.xds"] = full
    # facts for the database: lamp, steering-wheel centres (model space)
    geo = {"lamps": {0: pieces.centre("headlightL"), 1: pieces.centre("headlightR"),
                     2: pieces.centre("taillightL"), 3: pieces.centre("taillightR")},
           "steering_wheel": pieces.centre("steering_wheel"),
           "grips_mid": grips_mid,
           "min_z": min(p[2] for _, t, _, _ in lod0_out for p in t.p),
           "max_z": max(p[2] for _, t, _, _ in lod0_out for p in t.p),
           "thumb": [(t, sw) for _, t, _, sw, _ in lod1_out] + [(t, FLOOR) for t in fl1]}
    return out, geo, dz


# ----------------------------------------------------------------------------------------------
# Livery masks

def tga_rle(grey, w, h):
    """A 32-bit RLE TGA (type 10, bottom-left origin, as FM4's own masks) with R = G = B = A = grey."""
    head = struct.pack("<BBBHHBHHHHBB", 0, 0, 10, 0, 0, 0, 0, 0, w, h, 32, 8)
    # the packets in C when the library is there (newer_native.tga_rle_body); _tga_rle_py the reference
    nat = _newer_native()
    body = nat.tga_rle_body(grey, w, h) if nat else None
    if body is None or nat.CHECK:
        ref = _tga_rle_py(grey, w, h)
        if body is not None:
            nat.check("tga_rle", head + body, ref)
        return ref
    return head + body


def _tga_rle_py(grey, w, h):
    """tga_rle in Python (the reference)."""
    out = bytearray(struct.pack("<BBBHHBHHHHBB", 0, 0, 10, 0, 0, 0, 0, 0, w, h, 32, 8))
    for y in range(h - 1, -1, -1):
        row = grey[y * w:(y + 1) * w]
        x = 0
        while x < w:
            n = 1
            while x + n < w and n < 128 and row[x + n] == row[x]:
                n += 1
            if n > 1:
                out += bytes([0x80 | (n - 1)]) + bytes([row[x]]) * 4
                x += n
                continue
            n = 1
            while x + n < w and n < 128 and (x + n + 1 >= w or row[x + n] != row[x + n + 1]):
                n += 1
            out += bytes([n - 1]) + b"".join(bytes([v]) * 4 for v in row[x:x + n])
            x += n
    return bytes(out)


def livery_masks(src, report):
    """{file: bytes} of liverymasks\\: FM2023's five masks (BC4) as FM4's TGAs and its Masks.xml as it is, the
    same format and the same axes as FM4's [V: the R8's: each side's rectangle bounds the car's silhouette in
    the mask, its origin the rectangle's centre on all 313 FM4 disc cars].  Masks and rectangles are in the
    body texture's space: each view's region of the UV0 layout (the R8's charts and FM2023's TEXCOORD 3 charts
    lie inside them), where FM4 draws that view's vinyls - so they hold only with the layout in place
    (LIVERY_UVSET).  The axes name the car's world /
    physics frame (front +z), not FM4's model space (front -z): FM4's R8 says "-z" on Left / Right / Top while
    its paint's silhouette lies in those masks with x growing toward the model's +z (the rear) (hole-filled
    overlap 0.67 / 0.66 / 0.89 against 0.61 / 0.60 / 0.87 mirrored); FM2023's frame is that one, and the NSX's
    own masks fit its built model the same way with FM2023's "-z" (0.77 / 0.77 against 0.63 / 0.63).  The
    converter used to flip the z axes, which would have mirrored every side vinyl front to back."""
    out = OrderedDict()
    for rel, data in modelbin.entries(str(src.zip), ("liverymasks/*",)):
        name = rel.rsplit("/", 1)[-1].lower()
        if name.endswith(".swatchbin"):
            w, h, px = modelbin.swatch_rgba(data)
            out[name[:-len(".swatchbin")] + ".tga"] = tga_rle(px[0::4], w, h)
        elif name == "masks.xml":
            out["masks.xml"] = data
    report["livery masks"] = f"FM2023's: {', '.join(out)} (masks.xml as it is: the same axes as FM4's)"
    return out


# ----------------------------------------------------------------------------------------------
# The wheel

# FM2023 wheels are templates the game sizes at run time [V: acu_nsx_16's wheelLF / LR]: the face at a
# radius of 0.14 (lip), the outer face at x 0, the barrel (outer_rim, inner_rim) running x 0 to 1.0, a
# normalised width.  FM4's wheel model is real size, the tyre's mid-plane at x 0 and the outer face at -x
# (fm3conv.wheel_head_floats; the donor's head floats: lip radius 0.2655, x -0.1197..0.1252).
FM23_WHEEL_RADIUS = 0.140
WHEEL_BARREL = ("outer_rim", "inner_rim")
WHEEL_FACE_LIMIT = 0.5               # of the normalised width: a wheel's face is well inside it (0.125 on the NSX)
WHEEL_NUT_RADIUS = 0.215             # of the lip's radius: a centre-lock nut's pieces (a crested nut's reach 0.21)
WHEEL_CAP_RADIUS = 0.5               # of the lip's radius: a painted mesh inside it is a centre cap, not the face (wheel_roles)
# FM4's template rim: LOD0 modelled with the lip at the 14-inch radius, a
# 16-byte morph pool per vertex holding its 24-inch position; the wheel shader blends by (rim inches - 14) / 10,
# so one model is drawn at each axle's List_UpgradeRimSize* diameter.  FM4's staggered cars use it: 33 of the
# 36 disc-1 cars with front / rear rim sizes apart have a template stock wheel (the 3 others real-scale).  The
# lip radii: 0.194 / 0.324 m (factorywheels.LIP_14 / LIP_24; FM4's head float 8 of 273 morphing wheels).
LIP_14, LIP_24 = 0.194, 0.324
WHEEL_BLACK = (18, 18, 18, 0)
WHEEL_BLACK_DEPTH = 0.002            # an FM4 wire wheel's: wheel_black x -0.0963..-0.0943 at r 0.2100-0.2104
WHEEL_BLACK_SEGMENTS = 64
WHEEL_BLACK_INSET = 0.0005           # FM2023 wheel units (lip 0.14): the ring 0.5 mm inside the lip's edge
WHEEL_EDGE_BAND = 0.01               # FM2023 units: the wheel's edge, within this of the ring's radius (build_wheel)
WHEEL_FRONT_TOLERANCE = 0.0005       # an edge this far in front of the face plane moves the generated ring (build_wheel)
WHEEL_RING_SET_BACK = 0.002         # of the normalised width: a `black` ring this far behind the lip is moved (build_wheel)
BARREL_MAX = 80                      # sRGB: a painted barrel's brightest channel at most (barrel_colour)
# The knockoff's emblem (an FM2023 wheel badge material, `mfr_wheel_badge`: a wire wheel's knock-off cap, its relief
# only in the normal map over a flat silver) as a picture on FM4's `wheel_emblem`: FM4's knockoff and centre-cap
# decals (94 of the disc's 442 wheels; alpha the coverage, 255 on a whole cap as the Aston V8 Vantage's).  FM4 has
# no normal map there, so the relief is lit into the colour from KNOCKOFF_LIGHT (texture space: x right, y up,
# z out of the cap; from the upper left, as the FM2023 showroom shot).
PARAM_NORMAL_TEXTURE = 0xF9E8078D    # a material's normal map (..._nrml_...swatchbin) [I: on every FM2023 material
                                     # with one, the library's 1,015 `_nrml` textures]
WHEEL_PICTURE = 248                  # fits the wheel sheet's free half (512 x 256) with PICTURE_PAD round it
WHEEL_PICTURE_SMALL = 120            # eight to that half: a wheel with more than two pictures (build_wheel)
# Registry wheel_carbon_weave (the Jesko's carbon wheels: FM2023's `rim` and `lip` are carbonfiber.materialbin).  FM4's
# race shader packs have no carbon a wheel can use: carbon_fiber is the body's (no rim morph, not faded at speed under the
# blur disc), and the rim_carbon_fiber / 2 / 3 techniques are showroom-only (media\shaders\Cars\CustomCarShaders.xml:
# uiload true, inraceload false; not in shaders_v16.fxobj).  Taken by name the carbon `rim` fell to RIM_SILVER (it has no
# colour of its own) and the lip to `inner_rim`: a silver wheel.  Instead the weave goes into the wheel's own sheet: one
# picture of FM4's carbon tile (a 2 x 2 checker of tows, carbon_body_sheet's) mapped flat along the axle over the wheel's
# disc, on `rim` (alpha 0: the rim shader's sheen), so the rim morph, the blur pictures and the sheen all stay FM4's.
# WHEEL_WEAVE_TEXELS across the disc at one tow a texel: about 2.8 mm a tow on a 20-inch rim (FM4's LOD0 template is 14
# inches and grows with the rim; the body's carbon 2.9 mm)
WHEEL_WEAVE_TEXELS = 182
KNOCKOFF_LIGHT = (-0.45, 0.55, 0.70)


def wheel_badge(mat):
    """True for an FM2023 wheel badge whose picture is in its normal map (a wire wheel's knock-off)."""
    nrm = mat.eff.get(PARAM_NORMAL_TEXTURE, (None, None))
    return "wheel_badge" in mat.base.lower() and nrm[0] == 6 and bool(nrm[1])


def knockoff_picture(tex, mat, size=WHEEL_PICTURE, mask=None, sunken=False):
    """(w, h, RGBA bytes) of a wheel badge for `wheel_emblem`: the material's colour lit by its normal map
    (BC5, green up; modelbin.SWATCH_FORMATS), each texel the mean of the source texels it covers; alpha 255, or with
    mask (w, h, RGBA of an alpha mask, red) the mask's mean over the same texels.  sunken: the relief turned inside
    out, a dome lit as a recess."""
    w, h, px = tex.get(mat.eff[PARAM_NORMAL_TEXTURE][1])
    col = mat.colour or RIM_SILVER[:3]
    ll = math.sqrt(sum(v * v for v in KNOCKOFF_LIGHT))
    lx, ly, lz = (v / ll for v in KNOCKOFF_LIGHT)
    out = bytearray(size * size * 4)
    for j in range(size):
        y0, y1 = j * h // size, max(j * h // size + 1, (j + 1) * h // size)
        for i in range(size):
            x0, x1 = i * w // size, max(i * w // size + 1, (i + 1) * w // size)
            s, n = 0.0, 0
            for y in range(y0, y1):
                for x in range(x0, x1):
                    o = (y * w + x) * 4
                    nx, ny = px[o] / 127.5 - 1.0, px[o + 1] / 127.5 - 1.0
                    nz = math.sqrt(max(0.0, 1.0 - nx * nx - ny * ny))
                    if sunken:
                        nx, ny = -nx, -ny
                    s += (nx * lx + ny * ly + nz * lz) / lz
                    n += 1
            k = s / n
            o = (j * size + i) * 4
            a = 255
            if mask is not None:
                mw, mh, mpx = mask
                ys = range(y0 * mh // h, max(y0 * mh // h + 1, y1 * mh // h))
                xs = range(x0 * mw // w, max(x0 * mw // w + 1, x1 * mw // w))
                a = round(sum(mpx[(y * mw + x) * 4] for y in ys for x in xs) / (len(ys) * len(xs)))
            out[o:o + 4] = bytes(min(255, max(0, round(c * k))) for c in col) + bytes((a,))
    return size, size, out


RELIEF_INK = (196, 197, 200)    # the raised design's colour on a relief emblem (relief_picture): polished metal
RELIEF_GAIN = 2.5               # normal-map detail (|n.xy| less its local mean) to ink: the rings' flanks ink fully
RELIEF_BLUR = 6                 # texels (of the picture) the local mean reaches


def emblem_flat(tex, mat):
    """True when a centre-cap emblem's base picture holds no design (one colour under its mask, every channel's spread
    under 12 levels) but a normal map does: a make's rings raised only in the normal map over a light grey disc tinted
    near black.  emblem_picture drew such a cap as a plain disc."""
    if PARAM_NORMAL_TEXTURE not in mat.eff:
        return False
    base = tex.get(mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1])
    if base is None:
        return False
    w, h, px = base
    vals = [px[i:i + 3] for i in range(0, len(px), 4 * 37) if px[i + 3] > 128]
    return bool(vals) and all(max(v[k] for v in vals) - min(v[k] for v in vals) < 12 for k in range(3))


def relief_picture(tex, mat, size=WHEEL_PICTURE):
    """(w, h, RGBA bytes) of a centre-cap emblem whose design is only raised in its normal map (emblem_flat): the cap in
    the material's colour, the relief's flanks (the normal map's slope) in RELIEF_INK, closed over a texel so a ring's two
    flanks read as one line, alpha the mask's.  FM2023 shows the raised rings by their reflections; FM4's wheel_emblem
    is a flat picture, so the design is drawn in."""
    npic = tex.get(mat.eff[PARAM_NORMAL_TEXTURE][1])
    mk = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
    base = tex.get(mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1])
    col = mat.colour or (40, 40, 40)
    # the loops in C when the library is there (newer_native.relief); _relief_picture_py the reference
    nat = _newer_native()
    got = None
    if nat and npic is not None:
        src = mk if mk is not None else base
        got = nat.relief(npic, src, 0 if mk is not None else 3, size, col, RELIEF_INK, RELIEF_GAIN, RELIEF_BLUR)
    if got is None or nat.CHECK:
        ref = _relief_picture_py(npic, mk, base, col, size)
        if got is not None:
            nat.check("relief", bytes(got), bytes(ref))
        got = ref
    return size, size, got


def _relief_picture_py(npic, mk, base, col, size):
    """relief_picture's picture in Python (the reference of newer_native.relief): a bytearray, size x size RGBA."""
    nw, nh, npx = npic
    gx, gy = [0.0] * (size * size), [0.0] * (size * size)
    a = [255] * (size * size)
    for j in range(size):
        y0, y1 = j * nh // size, max(j * nh // size + 1, (j + 1) * nh // size)
        for i in range(size):
            x0, x1 = i * nw // size, max(i * nw // size + 1, (i + 1) * nw // size)
            sx = sy = 0.0
            n = 0
            for y in range(y0, y1):
                for x in range(x0, x1):
                    o = (y * nw + x) * 4
                    sx += npx[o] / 127.5 - 1.0
                    sy += npx[o + 1] / 127.5 - 1.0
                    n += 1
            gx[j * size + i], gy[j * size + i] = sx / n, sy / n
            src = mk if mk is not None else base
            if src is not None:
                sw, sh, spx = src
                ch = 0 if mk is not None else 3
                ys = range(j * sh // size, max(j * sh // size + 1, (j + 1) * sh // size))
                xs = range(i * sw // size, max(i * sw // size + 1, (i + 1) * sw // size))
                a[j * size + i] = round(sum(spx[(y * sw + x) * 4 + ch] for y in ys for x in xs) / (len(ys) * len(xs)))
    # the relief's detail: the normal less its local mean (RELIEF_BLUR texels round), so a domed badge's overall slope
    # (the whole disc tilting toward its edge) leaves the cap its colour and only the design's flanks ink
    bx, by = _box_blur(gx, size, RELIEF_BLUR), _box_blur(gy, size, RELIEF_BLUR)
    e = [min(1.0, RELIEF_GAIN * math.sqrt((gx[k] - bx[k]) ** 2 + (gy[k] - by[k]) ** 2)) for k in range(size * size)]
    closed = [max(e[yy * size + xx] for yy in range(max(0, j - 1), min(size, j + 2))
                  for xx in range(max(0, i - 1), min(size, i + 2))) for j in range(size) for i in range(size)]
    out = bytearray(size * size * 4)
    for k in range(size * size):
        t = closed[k]
        out[k * 4:k * 4 + 4] = bytes(round(col[c] * (1 - t) + RELIEF_INK[c] * t) for c in range(3)) + bytes((a[k],))
    return out


def emblem_picture(tex, mat, size=WHEEL_PICTURE, tint=None, mask_only=False):
    """(w, h, RGBA bytes) of a centre-cap emblem drawn by its own picture (`badge\\mfr_badge_ch1`: the 2015 Cayman
    GTS's Porsche crest, por_badge_017 base colour + alpha mask, UV0 0..1 over the cap) for `wheel_emblem`: each texel
    the mean of the source texels it covers, alpha the mask's (FM4's emblems: alpha the coverage), else the picture's.
    Without it the crest drew as one brown cell.  tint (sRGB): lettering in one colour, the
    picture's own only for its shape (a label: the A110's lip lettering, its base picture near black)."""
    base = tex.get(mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1])
    flat = None
    if base is None and mask_only and mat.colour:
        # no base picture, the design only in the mask, in the material's tint (registry wheel_tint_badges: the W16
        # hypercar's blue EB on its centre caps, bug_badge_002's mask; drawn flat it was a plain silver disc)
        mk = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
        if mk is None:
            return None
        flat = (mk[0], mk[1], mat.colour[:3])
    elif base is None:
        return None
    mk = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
    # the loop in C when the library is there (newer_native.emblem); _emblem_picture_py the reference
    nat = _newer_native()
    got = None
    if nat and (tint is None or len(tint) == 3):
        got = (nat.emblem(None, flat[0], flat[1], flat[2], tint, mk, size) if flat is not None
               else nat.emblem(base[2], base[0], base[1], None, tint, mk, size))
    if got is None or nat.CHECK:
        ref = _emblem_picture_py(base, flat, tint, mk, size)
        if got is not None:
            nat.check("emblem", bytes(got), bytes(ref))
        got = ref
    return size, size, got


def _emblem_picture_py(base, flat, tint, mk, size):
    """emblem_picture's picture in Python (the reference of newer_native.emblem): a bytearray, size x size RGBA."""
    if flat is not None:
        base = (flat[0], flat[1], bytes(v for _ in range(flat[0] * flat[1]) for v in (*flat[2], 255)))
    w, h, px = base
    if tint is not None:
        px = bytes(v for i in range(0, len(px), 4) for v in (*tint, px[i + 3]))
    out = bytearray(size * size * 4)
    for j in range(size):
        y0, y1 = j * h // size, max(j * h // size + 1, (j + 1) * h // size)
        for i in range(size):
            x0, x1 = i * w // size, max(i * w // size + 1, (i + 1) * w // size)
            acc, n = [0, 0, 0, 0], 0
            for y in range(y0, y1):
                for x in range(x0, x1):
                    o = (y * w + x) * 4
                    if mk is not None:
                        mo = ((y * mk[1] // h) * mk[0] + x * mk[0] // w) * 4
                        a = mk[2][mo]
                    else:
                        a = px[o + 3]
                    for k in range(3):
                        acc[k] += px[o + k]
                    acc[3] += a
                    n += 1
            o = (j * size + i) * 4
            out[o:o + 4] = bytes(round(v / n) for v in acc)
    return out


CREST_MONO_TAG = "crestmono:"   # a wheel_crest picture recoloured by crest_mono (build_wheel registers it in the TexCache)


def crest_mono(pic, levels):
    """(w, h, RGBA bytes): a picture recoloured by its luminance (0.299 R + 0.587 G + 0.114 B), the colour interpolated
    between levels [[luma, [r, g, b]], ...] (sorted by luma, held past the ends), alpha
    kept (registry wheel_crest "mono": a manual car's silver crest on a black cap from
    FM2023's coloured por_badge_001 - gold field silver, red bars and black detail dark)."""
    import numpy as np
    w, h, px = pic
    a = np.frombuffer(bytes(px), np.uint8).reshape(h, w, 4)
    lum = a[:, :, 0] * 0.299 + a[:, :, 1] * 0.587 + a[:, :, 2] * 0.114
    lv = sorted((float(l), [float(c) for c in rgb]) for l, rgb in levels)
    xs = [l for l, _ in lv]
    out = np.empty((h, w, 4), np.uint8)
    for k in range(3):
        out[:, :, k] = np.clip(np.rint(np.interp(lum, xs, [c[k] for _, c in lv])), 0, 255).astype(np.uint8)
    out[:, :, 3] = a[:, :, 3]
    return w, h, out.tobytes()


def ring_picture(tex, mat, box, width, rgb):
    """(w, h, RGBA bytes) of the part box = (u0, u1, v0, v1) of a wheel label's base picture, `width` texels across (its
    height to keep the shape), in one colour rgb, alpha the picture's alpha times its mask's (when it has one): each texel the
    mean of the source texels it covers (registry wheel_crest "ring")."""
    import numpy as np
    mk = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
    if modelbin.PARAM_BASE_TEXTURE not in mat.eff and mk is not None:
        # no base picture, the lettering only in the mask (a detail material in its tint: a centre-lock nut's
        # "TIGHTEN / OPEN" ring); before, such a ring stopped here
        sw_, sh_ = mk[0], mk[1]
        px = bytes(255 for _ in range(4)) * (sw_ * sh_)
    else:
        sw_, sh_, px = tex.get(mat.eff[modelbin.PARAM_BASE_TEXTURE][1])
    a = np.frombuffer(bytes(px), np.uint8).reshape(sh_, sw_, 4)[:, :, 3].astype(np.float64)
    if mk is not None:
        m = np.frombuffer(bytes(mk[2]), np.uint8).reshape(mk[1], mk[0], 4)[:, :, 0].astype(np.float64)
        a = a * m[np.arange(sh_) * mk[1] // sh_][:, np.arange(sw_) * mk[0] // sw_] / 255.0
    x0, x1 = int(box[0] * sw_), min(sw_, math.ceil(box[1] * sw_))
    y0, y1 = int(box[2] * sh_), min(sh_, math.ceil(box[3] * sh_))
    height = max(8, round(width * (y1 - y0) / (x1 - x0)))
    out = np.empty((height, width, 4), np.uint8)
    out[:, :, :3] = np.array(rgb[:3], np.uint8)
    for j in range(height):
        ya, yb = y0 + j * (y1 - y0) // height, max(y0 + j * (y1 - y0) // height + 1, y0 + (j + 1) * (y1 - y0) // height)
        for i in range(width):
            xa = x0 + i * (x1 - x0) // width
            xb = max(xa + 1, x0 + (i + 1) * (x1 - x0) // width)
            out[j, i, 3] = int(round(a[ya:yb, xa:xb].mean()))
    return width, height, out.tobytes()


def lettering_picture(tex, mat, box, width):
    """(w, h, RGBA bytes) of the part box = (u0, u1, v0, v1) of a wheel badge's base picture, colour and alpha, width
    texels across, its height to keep the shape: each texel the mean of the source texels it covers."""
    sw_, sh_, px = tex.get(mat.eff[modelbin.PARAM_BASE_TEXTURE][1])
    x0, x1 = int(box[0] * sw_), min(sw_, math.ceil(box[1] * sw_))
    y0, y1 = int(box[2] * sh_), min(sh_, math.ceil(box[3] * sh_))
    height = max(8, round(width * (y1 - y0) / (x1 - x0)))
    out = bytearray(width * height * 4)
    for j in range(height):
        ya, yb = y0 + j * (y1 - y0) // height, max(y0 + j * (y1 - y0) // height + 1, y0 + (j + 1) * (y1 - y0) // height)
        for i in range(width):
            xa, xb = x0 + i * (x1 - x0) // width, max(x0 + i * (x1 - x0) // width + 1, x0 + (i + 1) * (x1 - x0) // width)
            acc, n = [0, 0, 0, 0], 0
            for y in range(ya, yb):
                for x in range(xa, xb):
                    o = (y * sw_ + x) * 4
                    for k in range(4):
                        acc[k] += px[o + k]
                    n += 1
            o = (j * width + i) * 4
            out[o:o + 4] = bytes(round(v / n) for v in acc)
    return width, height, out


def wheel_black_ring(x, radius):
    """[(a, b, c)] FM2023-space triangles (outer face at x 0) of a band WHEEL_BLACK_DEPTH deep at `radius`, facing
    out: FM4's tyre placement reads LOD0 `wheel_black` (head floats 0 / 4 / 6 its x span, 10 its radius)."""
    out = []
    for k in range(WHEEL_BLACK_SEGMENTS):
        a0, a1 = (2 * math.pi * k / WHEEL_BLACK_SEGMENTS, 2 * math.pi * (k + 1) / WHEEL_BLACK_SEGMENTS)
        p = [(0.0, radius * math.cos(a0), radius * math.sin(a0)), (x, radius * math.cos(a0), radius * math.sin(a0)),
             (x, radius * math.cos(a1), radius * math.sin(a1)), (0.0, radius * math.cos(a1), radius * math.sin(a1))]
        out += [(p[0], p[2], p[1]), (p[0], p[3], p[2])]
    return out


def barrel_colour(rim_colour):
    """(r, g, b) of a painted wheel's barrel: the spokes' colour, scaled down to BARREL_MAX at its brightest.  FM4 gives
    the wheel's inside no shadow; FM4's own silver wheels store their barrel near black (the Evora
    '09's `outer_rim` (8, 10, 8), rim (167, 167, 167)), FM2023 draws its barrels black (blackframe).
    The 2023 Lotus Emira's silver paint (190, 199, 201) on the barrel and the disc behind the spokes
    drew the wheel's inside bright; the earlier ports' dark paints (58 to 73) are under the cap."""
    top = max(rim_colour)
    if top <= BARREL_MAX:
        return tuple(rim_colour)
    return tuple(round(c * BARREL_MAX / top) for c in rim_colour)


def wheel_material(mat, rim_colour, lip_is_barrel=False):
    """(FM4 wheel material, swatch RGBA) of an FM2023 wheel material, or None (left out).  rim_colour: the
    spokes' colour (sRGB), for the barrel. lip_is_barrel: the wheel has no `outer_rim` / `black`
    of its own (a wire wheel: `lip` x 0-0.0085 at the face, `inner_rim` the barrel from x 0.07
    behind the spokes). Its materials then take FM4's roles as FM4's own wire wheels have them
    (the E-type's among them: the face and its lip in `rim` / `chrome_rim` out to the full radius,
    `outer_rim` the barrel, x across the whole width at the lip's radius, `wheel_black` a 2 mm
    ring at the face's edge for the tyre placement): `lip` -> `rim`, FM2023's barrel `inner_rim`
    -> `outer_rim`, other metal -> `rim`; build_wheel adds the `wheel_black` ring. (The lip on
    `outer_rim` drew it near black, FM4 lighting that material as the barrel's inside.)

    Alpha 0 except on the badge, as FM4's own wheels have it: their texture
    under `rim`, `outer_rim`, `inner_rim`, `wheel_black` is alpha 0 (on `rim`
    255 only on small details; 9 wheels surveyed, the R8's `chrome_rim` 255).
    Alpha 255 everywhere drew the NSX's rim flat, without sheen."""
    n, fam = mat.name.lower(), mat.family
    if fam == "blur":
        return None                  # FM4's blur discs need rim pictures; REAL WHEELS blurs the `rim` shader
    if lip_is_barrel:
        if n == "inner_rim":
            return "outer_rim", tuple(rim_colour) + (0,)
        if n == "lip" or (fam == "metal" and n != "rim"):
            return "rim", (tuple(mat.colour) if mat.colour else RIM_SILVER[:3]) + (0,)
    if n in ("outer_rim", "inner_rim"):
        # the barrel: painted with the spokes
        # (FM2023's own is black, blackhole /
        # blackframe), no lighter than BARREL_MAX
        return n, barrel_colour(rim_colour) + (0,)
    if n == "black":
        return "wheel_black", WHEEL_BLACK
    if fam == "wheelpaint" or n == "rim":
        # `rim` is the wheel's face in every FM2023 wheel seen (the NSX's painted spokes, wheelpaint; a wire
        # wheel's spokes, metal)
        # FM2023's wheel paint colours (the paint shader's, MaterialLib.resolve): the NSX's stock wheel is a
        # dark metallic grey with a lighter lip and near-black lug nuts
        return "rim", (tuple(mat.colour) if mat.colour else RIM_SILVER[:3]) + (0,)
    if fam == "chrome" or "badge" in n:
        return "chrome_rim", (205, 205, 210, 255)
    if FH5_WHEEL_DETAIL and n == "detail" and fam == "metal":
        # an FH5 wheel's badge renamed: FM7's `wheel_badge` (the star on a hub cap) is FH5's `detail` on the same bright
        # metal; by its name it fell to `inner_rim`, which FM4 lights as the barrel's inside, and the star drew near black
        return "chrome_rim", (205, 205, 210, 255)
    return "inner_rim", (tuple(mat.colour) if mat.colour else (30, 30, 30)) + (0,)


def strip_tris(idx, restart):
    """Triangles of a triangle strip with restarts (FM4's primitive 6), in the strip's front-face order."""
    out, run = [], []
    for v in idx:
        if v == restart:
            run = []
            continue
        run.append(v)
        if len(run) >= 3:
            a, b, c = run[-3], run[-2], run[-1]
            if a != b and b != c and a != c:
                out.append((a, b, c) if (len(run) - 3) % 2 == 0 else (b, a, c))
    return out


def carbin_tris(part, sub, mat):
    """[Tri] of one FM4 subsection (positions: part offset + xyz * s * |max|)."""
    fl = part.floats()
    hm = math.sqrt(sum(x * x for x in fl[6:9]))
    pool = part.pool_lod0 if sub.lod == 0 else part.pool_lod
    big = sub.ib.size == 4

    def pos(i):
        q = struct.unpack_from(">4h", pool.data, i * pool.stride)
        k = q[3] / 32767 * hm / 32767
        return (fl[0] + q[0] * k, fl[1] + q[1] * k, fl[2] + q[2] * k)
    return [Tri((pos(a), pos(b), pos(c)), mat) for a, b, c in
            strip_tris(sub.ib.indices(), 0x00FFFFFF if big else 0xFFFF)]


def donor_wheel_texels(donor):
    """{FM4 wheel material: its commonest LOD0 texel (RGBA)} of the donor's own wheel (wheel_lod0.xds under each
    subsection's UV0): FM4's polished wheels store their metals dark, the reflections come from the shader (a wire
    wheel of FM4's: spokes `rim` (134, 132, 132, 0), lip `outer_rim` (71, 71, 71, 0), barrel `inner_rim` (82, 82, 82, 0))."""
    files = donor_wheel_files(donor)
    if "wheel_lod0.xds" not in files:
        return {}
    w, h, px = xds.Xds(files["wheel_lod0.xds"]).decode_rgba()
    c = carbin.Carbin.parse(next(v for k, v in files.items() if k.endswith(".carbin")))
    out = {}
    for p in c.model.parts:
        for s in p.subs:
            if s.lod != 0:
                continue
            tr = struct.unpack(">8f", s.uvx)
            cols = Counter()
            for i in {i for t in strip_tris(s.ib.indices(), 0x00FFFFFF if s.ib.size == 4 else 0xFFFF) for i in t}:
                q = struct.unpack_from(">4h4H", p.pool_lod0.data, i * p.pool_lod0.stride)
                u, v = tr[0] + q[4] / 65535 * tr[1], tr[2] + q[5] / 65535 * tr[3]
                o = (int(v % 1 * h) * w + int(u % 1 * w)) * 4
                cols[tuple(px[o:o + 4])] += 1
            if cols:
                out.setdefault(s.material.lower(), cols.most_common(1)[0][0])
    return out


def donor_wheel_files(donor):
    """{file name (lower case): bytes} of an FM4 car's own wheel: its zip on FM4's disc 1 (media\\wheels\\<Media>.zip),
    else its media\\wheels\\<Media>\\ folder in the FM4 package that carries the car (the Cayman R '12, the 2015
    Cayman GTS's donor, is a Porsche Expansion Pack car)."""
    from fzip import FZip
    disc = DATA / "extracted" / "disc1" / "media" / "wheels" / f"{donor}.zip"
    if disc.is_file():
        z = FZip(disc)
        files = {i.filename.lower().rsplit("/", 1)[-1]: z.read(i) for i in z.infos()}
        z.close()
        return files
    got = model3car.fm4_pack_zip(donor)
    if got is None:
        raise ConvError(f"{donor}: no wheel on FM4's disc 1 and not in the package index")
    z, close, rec = got
    prefix = f"media/wheels/{donor.lower()}/"
    files = {i.filename.lower().rsplit("/", 1)[-1]: z.read(i) for i in z.infos() if i.filename.lower().startswith(prefix)}
    close()
    if not files:
        raise ConvError(f"{donor}: no media\\wheels\\{donor}\\ in {rec['display']} ({rec['zip']})")
    return files


def donor_wheel(donor):
    files = donor_wheel_files(donor)
    return carbin.Carbin.parse(next(v for k, v in files.items() if k.endswith(".carbin")))


# registry "tire_stripe": {"rgb": [r, g, b], "band": [f0, f1], "why"} - a coloured band on the tyres' sidewalls (a source
# car's coloured sidewall stripe, which FM2023 keeps in its database).  FM4 draws a car's tyres from
# game:\media\wheels\tire<t><MediaName>\ when that folder exists, else from the generic set of the tyre type
# (game:\media\wheels\tire<t>\, the disc's tirea.zip / TireB.zip / TireC.zip): sub_82909888 builds the car's path first
# (hzcar.build_tires ships such copies for small rims; the disc's TireACIT_C1_11.zip and others are FM4's own).  The
# generic sidewalls are single-channel pictures (k_DXT5A) that the sidewall's pixel shader (6F117751AD9CF86A) reads in
# three channels, so a colour copy draws in colour.  Each set goes into the car's package as media\wheels\
# Tire<T><media>\ (its model renamed tire<t><media>.carbin, as FM4's own per-car sets), its sidewall picture copied in
# colour (DXT5, square: its rows doubled, the UVs are normalised) with the band painted on the rows where the set's own
# LOD0 sidewall lies at radius fraction f0..f1 from the rim (0) to the tread's shoulder (1), the rubber's texture kept as
# the band's shading.  Made from the player's own FM4 files at conversion time.  Unset, no files.
TIRE_SETS = ("a", "b", "c")


def tire_set_files(t):
    """{file name (lower case): bytes} of FM4's tyre set `t` (disc 1's media\\wheels\\tire<t>.zip, its name in any case)."""
    from fzip import FZip
    wheels = DATA / "extracted" / "disc1" / "media" / "wheels"
    want = f"tire{t}.zip"
    path = next((p for p in wheels.iterdir() if p.name.lower() == want), None) if wheels.is_dir() else None
    if path is None:
        raise ConvError(f"registry tire_stripe: FM4's tyre set {want} is not on disc 1 ({wheels})")
    z = FZip(path)
    files = {i.filename.lower().rsplit("/", 1)[-1]: z.read(i) for i in z.infos()}
    z.close()
    return files


def _tire_sidewall_tris(cb_data):
    """[(radii (3), v (3))] of a tyre model's LOD0 `sidewall` triangles (radius about the axle, x the tyre's width)."""
    out = []
    for p in carbin.Carbin.parse(cb_data).model.parts:
        fl = struct.unpack(">9f", p.xform)
        hm = math.sqrt(sum(x * x for x in fl[6:9]))
        pool = p.pool_lod0
        if pool is None or pool.count == 0:
            continue
        n16 = pool.stride // 2
        q = struct.unpack(f">{pool.count * n16}h", pool.data[:pool.count * pool.stride])
        uq = struct.unpack(f">{pool.count * n16}H", pool.data[:pool.count * pool.stride])
        for sub in p.subs:
            if sub.lod != 0 or sub.material.lower() != "sidewall":
                continue
            tr = struct.unpack(">8f", sub.uvx)
            for t in strip_tris(sub.ib.indices(), 0x00FFFFFF if sub.ib.size == 4 else 0xFFFF):
                if max(t) >= pool.count:
                    continue
                rs, vs = [], []
                for i in t:
                    o = i * n16
                    s = q[o + 3] / 32767 * hm / 32767
                    y, z = fl[1] + q[o + 1] * s, fl[2] + q[o + 2] * s
                    rs.append(math.hypot(y, z))
                    vs.append(tr[2] + uq[o + 5] / 65535 * tr[3])
                out.append((rs, vs))
    return out


TIRE_FLAT_NORMAL = (127, 127)        # the generic sidewall normal maps' (k_DXN) value on their plain, unembossed rows
TIRE_STRIP_GAP = 0.15                # a gap in the sidewall's v wider than this separates two of the picture's strips


def tire_one_strip_a_side(cb_data, rep_parts=None):
    """A tyre model's bytes with each sidewall side (x < 0, x > 0) on one strip of its picture.  FM4's tirea gives its -x
    side some stretches on the strip its +x side uses (v 0.67-1.0, besides its own 0-0.34)
    with other ring spacing, so a band painted by rows came out at two widths along that
    side. A side's vertices on a strip the other side also uses (and that is the other's
    only one) take the v their radius has on the side's own strip (interpolated along its
    rings); u is unchanged. Only the car's copy of the set changes (tire<t><media>.carbin)."""
    t = carbin.Carbin.parse(cb_data)
    moved = 0
    for p in t.model.parts:
        pool = p.pool_lod0
        if pool is None or pool.count == 0:
            continue
        fl = struct.unpack(">9f", p.xform)
        hm = math.sqrt(sum(x * x for x in fl[6:9]))
        n16 = pool.stride // 2
        q = struct.unpack(f">{pool.count * n16}h", pool.data[:pool.count * pool.stride])
        buf = bytearray(pool.data)
        side_subs = [s for s in p.subs if s.lod == 0 and s.material.lower() == "sidewall"]
        other = set()
        for s in p.subs:
            if s.lod == 0 and s.material.lower() != "sidewall":
                other.update(i for tri in strip_tris(s.ib.indices(), 0x00FFFFFF if s.ib.size == 4 else 0xFFFF) for i in tri)
        for s in side_subs:
            tr = struct.unpack(">8f", s.uvx)
            verts = {}
            for tri in strip_tris(s.ib.indices(), 0x00FFFFFF if s.ib.size == 4 else 0xFFFF):
                for i in tri:
                    if i >= pool.count or i in other or i in verts:
                        continue
                    o = i * n16
                    sc = q[o + 3] / 32767 * hm / 32767
                    x, y, z = fl[0] + q[o] * sc, fl[1] + q[o + 1] * sc, fl[2] + q[o + 2] * sc
                    uv = struct.unpack_from(">H", buf, i * pool.stride + 10)[0]
                    verts[i] = (x > 0, math.hypot(y, z), tr[2] + uv / 65535 * tr[3])
            if not verts:
                continue
            vs = sorted({round(v[2], 5) for v in verts.values()})
            strips, start = [], vs[0]
            for a, b in zip(vs, vs[1:]):
                if b - a > TIRE_STRIP_GAP:
                    strips.append((start, a))
                    start = b
            strips.append((start, vs[-1]))

            def strip_of(v):
                return next(k for k, (a, b) in enumerate(strips) if a - 1e-6 <= v <= b + 1e-6)
            use = defaultdict(set)
            for side, r, v in verts.values():
                use[side].add(strip_of(round(v, 5)))
            for side in (False, True):
                own = use[side] - use[not side]
                shared = use[side] & use[not side]
                if not own or not shared or len(use[not side]) != 1:
                    continue
                ring = sorted({(r, v) for sd, r, v in verts.values() if sd == side and strip_of(round(v, 5)) in own})

                def v_at(r):
                    if r <= ring[0][0]:
                        return ring[0][1]
                    for (r0, v0), (r1, v1) in zip(ring, ring[1:]):
                        if r0 <= r <= r1:
                            return v0 + (r - r0) / (r1 - r0) * (v1 - v0) if r1 > r0 else v0
                    return ring[-1][1]
                for i, (sd, r, v) in verts.items():
                    if sd == side and strip_of(round(v, 5)) in shared:
                        nv = v_at(r)
                        struct.pack_into(">H", buf, i * pool.stride + 10,
                                         max(0, min(65535, round((nv - tr[2]) / tr[3] * 65535))))
                        moved += 1
        pool.data = bytes(buf)
    if rep_parts is not None and moved:
        rep_parts.append(f"{moved} sidewall vertices onto their side's own strip")
    return t.to_bytes() if moved else cb_data


def _tire_band_rows(files, t, band, w, h):
    """[(row, cover 0..1)] of set `t`'s sidewall pictures (w x h) that the band covers, and the sidewall's radius range."""
    cb = next((v for k, v in files.items() if k.endswith(".carbin") and not k.endswith("_s.carbin")), None)
    if cb is None:
        raise ConvError(f"registry tire_stripe: tyre set {t} has no model")
    tris = _tire_sidewall_tris(cb)
    if not tris:
        raise ConvError(f"registry tire_stripe: tyre set {t}'s model has no LOD0 sidewall")
    rmin = min(min(r) for r, _ in tris)
    rmax = max(max(r) for r, _ in tris)

    def frac_at(v):
        # the radius fraction where the sidewall's triangles cross the row at v (its rings: one radius a row)
        got = []
        for rs, vs in tris:
            if not min(vs) <= v <= max(vs):
                continue
            for a, b in ((0, 1), (1, 2), (2, 0)):
                if vs[a] != vs[b] and min(vs[a], vs[b]) <= v <= max(vs[a], vs[b]):
                    k = (v - vs[a]) / (vs[b] - vs[a])
                    got.append(rs[a] + k * (rs[b] - rs[a]))
        return None if not got else (sum(got) / len(got) - rmin) / (rmax - rmin)
    f0, f1 = float(band[0]), float(band[1])
    rows = []
    for y in range(h):
        lo, hi = frac_at(y / h), frac_at((y + 1) / h)
        if lo is None or hi is None:
            continue
        a, b = min(lo, hi), max(lo, hi)
        cover = (max(0.0, min(b, f1) - max(a, f0)) / (b - a)) if b > a else (1.0 if f0 <= a <= f1 else 0.0)
        if cover > 0.0:
            rows.append((y, cover))
    return rows, rmin, rmax


def _square_rows(px, w, h, name):
    """A w x h RGBA picture (w = 2^k x h) as w x w, each row repeated (the UVs are normalised)."""
    if w == h:
        return bytes(px)
    if w < h or w % h:
        raise ConvError(f"registry tire_stripe: {name} is {w} x {h}")
    rep_rows = w // h
    sq = bytearray()
    for y in range(h):
        sq += bytes(px[y * w * 4:(y + 1) * w * 4]) * rep_rows
    return bytes(sq)


def write_xds_dxn(rgba, size):
    """A square two-channel picture (R = x, G = y) as an FM4 k_DXN normal map (format 49, unsigned, as FM4's own sidewall
    normals) with box-filtered mips down to 32 x 32: each BC5 block the alpha halves of two BC3 blocks (model3car's
    encoder, its C path when there), x then y."""
    levels = [rgba]
    s = size
    while s > 32:
        levels.append(model3car.downscale(levels[-1], s))
        s //= 2
    data = bytearray()
    offsets = []
    for li, lv in enumerate(levels):
        ls = size >> li
        wb = ls // 4
        halves = []
        for ch in (0, 1):
            a = bytearray(lv)
            a[3::4] = lv[ch::4]
            halves.append(model3car.dxt5_blocks(bytes(a), ls))
        n = wb * wb
        lin = bytearray(n * 16)
        for k in range(n):
            lin[k * 16:k * 16 + 8] = halves[0][k * 16:k * 16 + 8]
            lin[k * 16 + 8:k * 16 + 16] = halves[1][k * 16:k * 16 + 8]
        pitch = max(32, xds.align(wb, 32))
        rows = xds.align(wb, 32)
        raw = bytearray(xds.align(pitch * rows * 16, 4096))
        xds.tile_into(raw, lin, wb, wb, pitch, 16)
        offsets.append(len(data))
        data += xds.endian_swap(raw, 1)
    mip_addr = offsets[1] if len(levels) > 1 else 0
    d0 = (1 << 31) | ((size // 32) << 22) | 0x02
    d1 = (1 << 6) | 49
    d2 = (size - 1) | ((size - 1) << 13)
    d3 = 0x00000D10
    d4 = (len(levels) - 1) << 6
    d5 = mip_addr | (1 << 9)
    return model3car.XDS_HEADER + struct.pack(">6I", d0, d1, d2, d3, d4, d5) + bytes(data)


def tire_stripe_pictures(files, t, rgb, band, rep_parts):
    """(colour, normal map) .xds bytes of set `t`'s sidewall with the band: the colour copy (DXT5) with the band in one flat
    colour, the normal map (DXN) flat under it, so the set's embossing does not show through the band."""
    clr = files.get(f"sidewall{t}_clr.xds")
    nrm = files.get(f"sidewall{t}_nrm.xds")
    if clr is None or nrm is None:
        raise ConvError(f"registry tire_stripe: tyre set {t} has no sidewall{t}_clr.xds / _nrm.xds")
    w, h, src = xds.Xds(clr, f"sidewall{t}_clr.xds").decode_rgba()
    nw, nh, nsrc = xds.Xds(nrm, f"sidewall{t}_nrm.xds").decode_rgba()
    if (nw, nh) != (w, h):
        raise ConvError(f"registry tire_stripe: tyre set {t}'s sidewall pictures differ in size")
    rows, rmin, rmax = _tire_band_rows(files, t, band, w, h)
    out, nout = bytearray(src), bytearray(nsrc)
    for y, cover in rows:
        for x in range(w):
            o = (y * w + x) * 4
            for k in range(3):
                out[o + k] = round(src[o + k] * (1.0 - cover) + rgb[k] * cover)
            for k in range(2):
                nout[o + k] = round(nsrc[o + k] * (1.0 - cover) + TIRE_FLAT_NORMAL[k] * cover)
    for i in range(3, len(out), 4):
        out[i] = 255
    rep_parts.append(f"{t} {len(rows)} of {h} rows (radius {rmin:.3f}..{rmax:.3f})")
    return (model3car.write_xds_dxt5(_square_rows(out, w, h, f"sidewall{t}_clr.xds"), w),
            write_xds_dxn(_square_rows(nout, w, h, f"sidewall{t}_nrm.xds"), w))


def pool_points(p, pool):
    """Model-space positions of a carbin part pool's vertices (32-byte vertices: four s16, direction times
    length over the part's half-extent, about the part offset; fm3conv.wheel_head_floats' decoding)."""
    fl = struct.unpack(">9f", p.xform)
    hm = math.sqrt(sum(x * x for x in fl[6:9]))
    out = []
    for i in range(pool.count):
        q = struct.unpack_from(">4h", pool.data, i * pool.stride)
        k = q[3] / 32767 * hm / 32767
        out.append((fl[0] + q[0] * k, fl[1] + q[1] * k, fl[2] + q[2] * k))
    return out


def template_morph(p):
    """Make the wheel part an FM4 template rim: part flag 1 and the 16-byte per-vertex
    pools (target, then base; fm3conv.f16_position) - LOD0 targets pushed out radially
    about the axle (x kept) by LIP_24 / LIP_14, LOD1-5 the base twice [V: FM4's 273
    morphing wheels; their growth is about 1.67 x the base radius at every radius]."""
    k = LIP_24 / LIP_14
    base0 = pool_points(p, p.pool_lod0)
    base = pool_points(p, p.pool_lod)
    a0 = b"".join(fm3conv.f16_position((x, y * k, z * k)) + fm3conv.f16_position((x, y, z)) for x, y, z in base0)
    a1 = b"".join(fm3conv.f16_position(b) * 2 for b in base)
    p.flag = 1
    p.aux_lod0 = model3car._pool(len(base0), 16, a0)
    p.aux_lod = model3car._pool(len(base), 16, a1)


def wheel_roles(md, mats, report):
    """FM2023 wheel materials renamed to the roles the NSX's names carry, for a wheel that has neither `rim` nor
    `outer_rim` (the 2015 Cayman GTS's: its face `rim2`, its barrel `hub`, a black frame
    from the face to the inner edge at the lip's radius). Taken by name the wheel went down
    the wire-wheel path (lip_is_barrel): its small inner tube became the barrel, FM4's tyre
    spanned 6 cm of the wheel's width and drew narrow and round. By shape: the barrel is
    the mesh spanning x 0..1 (under 0.05 to over 0.95 of the normalised width) out to the
    lip's radius; the face the painted mesh with the most triangles. mats changed in place."""
    names = {m.name.lower() for m in mats.values()}
    if names & {"rim", "outer_rim"}:
        return
    ext = defaultdict(lambda: [1e9, -1e9, 0.0, 0])     # material id -> x min, x max, radius max, triangles
    # the race LOD0 meshes; a wheel with none (the 2023 Lotus Emira's: its showroom meshes serve LOD0, levels "0S")
    # is read off those
    race0 = any("0" in m["levels"] and "S" not in m["levels"] for m in md.meshes)
    for m in md.meshes:
        if "0" not in m["levels"] or ("S" in m["levels"] and race0):
            continue
        e = ext[m["material"]]
        for tri in md.triangles(m):
            e[3] += 1
            for p in tri:
                e[0], e[1] = min(e[0], p[0]), max(e[1], p[0])
                e[2] = max(e[2], math.hypot(p[1], p[2]))
    lip_r = max((e[2] for mid, e in ext.items() if mats[mid].name.lower() == "lip"), default=0.0)
    # not the painted face, nor an `inner_rim` (the barrel's back by name): the Emira's face `rim2` reaches x 1.0 too
    # (a flange ring at the barrel's back edge), and its `inner_rim` spans the width beside its barrel `hub`
    barrel = [mid for mid, e in ext.items() if e[0] < 0.05 and e[1] > 0.95 and lip_r and e[2] >= 0.97 * lip_r
              and mats[mid].family not in ("blur", "blackhole", "wheelpaint")
              and mats[mid].name.lower() not in WHEEL_BARREL]
    face = max((mid for mid, e in ext.items() if mats[mid].family == "wheelpaint"
                and mats[mid].name.lower() not in ("lip", "lug", "inner_rim") and "badge" not in mats[mid].name.lower()),
               key=lambda mid: ext[mid][3], default=None)
    done = []
    if face is None or (lip_r and ext[face][2] < WHEEL_CAP_RADIUS * lip_r):
        # A bare-metal wheel whose only wheel paint is its centre cap (a forged bronze wheel: face `rim2` and `lip` FM2023 `metal\bronze` (197, 161, 126), the cap 90 triangles of grey paint out to
        # 0.12 of the lip's radius).  Taken by paint, the cap was the face and the spokes and lip fell to `inner_rim`.  The
        # face is then the metal mesh reaching the lip's radius from the front with the most triangles; it and the lip
        # take the role of paint in their own colour (FM4's own bronze wheels store theirs on `rim` at full brightness,
        # alpha 0: the Stratos '74 (192, 128, 87), the 330 P4 (200, 147, 85), the WRX STI '08 (161, 117, 79)), so the
        # barrel, the blur stand-ins and the rim pictures follow it as on a painted wheel
        metal = [mid for mid, e in ext.items() if mats[mid].family in ("metal", "chrome") and e[0] < 0.05
                 and lip_r and e[2] >= 0.9 * lip_r and mats[mid].name.lower() not in ("lip", "lug") + WHEEL_BARREL]
        if not metal:
            return
        face = max(metal, key=lambda mid: ext[mid][3])
        for mid, m in list(mats.items()):
            if mid == face or m.name.lower() == "lip" and m.family in ("metal", "chrome"):
                mats[mid] = Mat(m.name, m.base, m.shader, "wheelpaint", m.colour, m.eff)
                done.append(f"{m.name} bare {m.family} {m.colour} as the wheel's colour")
    if not barrel:
        return
    for mid, role in [(barrel[0], "outer_rim"), (face, "rim")]:
        m = mats[mid]
        mats[mid] = Mat(role, m.base, m.shader, m.family, m.colour, m.eff)
        done.append(f"{m.name} -> {role}")
    report["wheel roles"] = "by shape (no rim / outer_rim by name): " + ", ".join(done)


# FM4's spinning-wheel stand-in (-1.4). With REAL WHEELS off FM4 hides a wheel's `rim` (the spokes
# and the lip, ps 36DF: alpha 1 - b) from about 22 km/h and shows `blur_lip` (ps 75B3: alpha b) and
# the `blur_rim` disc (ps 10BE) with the four rim pictures wheel0..3.xds cross-faded by the wheel's
# spin (sharp -> plain disc); `inner_rim` (ps AB9B) is drawn at every speed [V: the Abarth 500's
# LOD1 subsections' index counts against the shaders' draws: rim 3,359, blur_lip 1,799, inner_rim
# 645, blur_rim 700]. FM2023's wheels carry the same two stand-ins as meshes (blurRim_LOD0-5 /
# blurLip_LOD0-5, `specialcase\wheelblur` / `wheelblur_lip`, Forza's own convention), which the
# converter had left out: at speed the ports drew no face, only the dark barrel (with REAL WHEELS
# off). Far cars (LOD4-5) draw only the pictures, which the ports' wheels did not have at all. The
# pictures [V: FM4's R8 V10, Abarth 500, Evora wheel0..3.xds, 256 texels]: colour the face's own,
# alpha its coverage (0 in the gaps, so the barrel and the brake show through), wheel1 / 2 / 3 the
# sharp one averaged round the axle over 24 / 48 / ~120 degrees (a box fitted on three wheels, rms
# 7-10 levels), their alpha lifted toward 255 by 4, 6, 16 % (the same on all three).
BLUR_PICTURE = 256
BLUR_PICTURE_DEG = (0, 24, 48, 120)
BLUR_PICTURE_LIFT = (0.0, 0.04, 0.06, 0.16)
BLUR_DISC_UV = 0.94                  # the disc's diameter in picture UV (a margin for mips)
BLUR_FACE = ("rim", "chrome_rim", "wheel_emblem")   # FM4's wheel materials hidden at speed: what the pictures show
BLUR_SUPERSAMPLE = 2
# The outer step (from a preview sheet).  FM2023's blurLip is the
# wheel's outer step and lip in 3D (the 2016 NSX's: from 0.84 of the face's radius, the step up to 2.7 cm deep at the
# template's size), as FM4's own R8's blur_lip is; FM4's R8 disc stops at 0.96 of its radius and its pictures are partly
# clear there.  Pictures opaque over the step drew it as one flat band about 17 % of the radius wide round a see-through
# middle.  Where the blurLip is such an outer ring (from over half the disc's
# radius, starting inside it: not on a wire wheel whose blurLip also covers the knock-off at the centre), the
# pictures are clear from the blurLip's inner radius out (BLUR_STEP_FADE texels of fade), blur_lip takes per triangle the
# swatch of the surface it stands for (the face's front-most BLUR_FACE swatch round the axle at its radius: the step's
# paint, the lip's colour only on the lip), and the blurred spokes are denser: wheel1..3's coverage x
# BLUR_SPOKE_GAIN ** (k / 3) (wheel0 must match the 3D spokes at the switch).
BLUR_STEP_FADE = 2
BLUR_SPOKE_GAIN = 1.6
BLUR_STEP_RINGS = 128                # the swatch vote's rings over the disc's radius


def blur_disc_uv(y, z, radius):
    """(u, v) on the rim pictures of an FM2023 wheel point (y, z) for a disc of `radius` (FM2023 units)."""
    k = 0.5 * BLUR_DISC_UV / radius
    return 0.5 + y * k, 0.5 + z * k


# registry rim_paint "body": the sidecar beside the package's zip (fm4\src\game\rim_paint.cpp)
RIM_PAINT_FILE = b'<RimPaint Source="body"/>\r\n'
# registry wheel_rear: the marker beside the package's zip that keeps the wheel's `_rightside` model on the rear axle
# (fm4\src\game\rear_wheel.cpp)
REAR_WHEEL_FILE = b'<RearWheel Slot="rightside"/>\r\n'


def zone_swatch(rgb):
    """A registry wheel_zones / wheel_fills colour as a swatch: [r, g, b] at alpha 0, or [r, g, b, a]."""
    c = tuple(int(v) for v in rgb)
    return c[:3] + (c[3] if len(c) > 3 else 0,)


def ring_swatches(faces, outer, n=256, voting=frozenset()):
    """[swatch or None] per ring (BLUR_STEP_RINGS over 0..outer, FM2023 units) of a wheel's LOD0 face seen along the axle:
    the swatch most of the ring's front-most BLUR_FACE surfaces carry (flat-coloured faces only; pictures and other
    materials do not vote).  voting: indices of picture faces that vote with their swatch all the same (registry
    wheel_carbon_weave: the woven carbon, its swatch the weave's mean)."""
    zb = [math.inf] * (n * n)
    who = [-1] * (n * n)
    for fi, (pts, m4, sw, uvs) in enumerate(faces):
        xs = [(0.5 + p[1] / (2 * outer)) * n for p in pts]
        ys = [(0.5 + p[2] / (2 * outer)) * n for p in pts]
        area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0])
        if abs(area) < 1e-12:
            continue
        for j in range(max(0, int(math.floor(min(ys)))), min(n - 1, int(math.ceil(max(ys)))) + 1):
            py = j + 0.5
            for i in range(max(0, int(math.floor(min(xs)))), min(n - 1, int(math.ceil(max(xs)))) + 1):
                px = i + 0.5
                w0 = ((xs[1] - px) * (ys[2] - py) - (xs[2] - px) * (ys[1] - py)) / area
                w1 = ((xs[2] - px) * (ys[0] - py) - (xs[0] - px) * (ys[2] - py)) / area
                w2 = 1.0 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                d = w0 * pts[0][0] + w1 * pts[1][0] + w2 * pts[2][0]
                o = j * n + i
                if d < zb[o]:
                    zb[o], who[o] = d, fi
    votes = [Counter() for _ in range(BLUR_STEP_RINGS)]
    for j in range(n):
        for i in range(n):
            fi = who[j * n + i]
            if fi < 0 or faces[fi][1] not in BLUR_FACE or (faces[fi][3] is not None and fi not in voting):
                continue
            r = math.hypot(i + 0.5 - n / 2, j + 0.5 - n / 2) / (n / 2)
            if r < 1.0:
                votes[int(r * BLUR_STEP_RINGS)][tuple(faces[fi][2])] += 1
    return [v.most_common(1)[0][0] if v else None for v in votes]


def rim_pictures(faces, sheet, sheet_size, radius, clear_from=None, gain=1.0):
    """[RGBA bytes] of FM4's four rim pictures (BLUR_PICTURE square, sharp to plain disc) of a wheel's LOD0 face, seen
    from outside along the axle in blur_disc_uv's mapping.  faces: [(FM2023 points, FM4 material, swatch RGBA, sheet UV
    per point or None)]; sheet: the wheel sheet's RGBA (`sheet_size` square) for the faces that carry a picture.  The
    nearest surface wins (FM2023's outer face at x 0, inboard +x); alpha = a BLUR_FACE surface there, colour its texel
    shaded by how squarely it faces the axle (spoke sides darker, as FM4's own pictures)."""
    # the loops in C when the library is there (_rim_pictures_c); _rim_pictures_py the reference
    nat = _newer_native()
    got = _rim_pictures_c(nat, faces, sheet, sheet_size, radius, clear_from, gain) if nat else None
    if got is None or nat.CHECK:
        ref = _rim_pictures_py(faces, sheet, sheet_size, radius, clear_from, gain)
        if got is not None:
            nat.check("rim_pictures", got, ref)
        got = ref
    return got


_rim_grids = {}


def _rim_grid(s, nr, na):
    """rim_pictures' fixed grids for an s-texel picture (computed once, by Python's math as rim_pictures does): the polar
    grid's texels (array('q'), nr x na), each texel center's distance from the center (array('d')) and polar step
    (array('q'))."""
    from array import array
    key = (s, nr, na)
    if key not in _rim_grids:
        c0 = s / 2
        ring = array("q")
        for r in range(nr):
            for k in range(na):
                th = 2 * math.pi * k / na
                i = min(s - 1, max(0, int(c0 + r * math.cos(th))))
                j = min(s - 1, max(0, int(c0 + r * math.sin(th))))
                ring.append(j * s + i)
        hyp, kidx = array("d"), array("q")
        for j in range(s):
            for i in range(s):
                dx, dy = i + 0.5 - c0, j + 0.5 - c0
                hyp.append(math.hypot(dx, dy))
                kidx.append(int(round(math.atan2(dy, dx) / (2 * math.pi) * na)) % na)
        _rim_grids[key] = (ring, hyp, kidx)
    return _rim_grids[key]


def _rim_pictures_c(nat, faces, sheet, sheet_size, radius, clear_from, gain):
    """rim_pictures through newer_native (rim_raster, rim_polar, rim_image), or None."""
    from array import array
    pts, face, sw, has_uv, uvs = array("d"), bytearray(), array("i"), bytearray(), array("d")
    for p3, m4, swc, uv3 in faces:
        if len(p3) != 3 or any(len(p) != 3 for p in p3) or len(swc) < 3 or any(type(c) is not int for c in swc[:3]):
            return None
        pts.extend(c for p in p3 for c in p)
        face.append(1 if m4 in BLUR_FACE else 0)
        sw.extend(swc[:3])
        if uv3 is None:
            has_uv.append(0)
            uvs.extend((0.0,) * 6)
        else:
            if len(uv3) != 3 or any(len(q) != 2 for q in uv3):
                return None
            has_uv.append(1)
            uvs.extend(c for q in uv3 for c in q)
    s, ss = BLUR_PICTURE, BLUR_SUPERSAMPLE
    got = nat.rim_raster(pts, bytes(face), sw, bytes(has_uv), uvs, sheet, sheet_size, radius, BLUR_DISC_UV, s, ss)
    if got is None:
        return None
    alpha, pre = got
    c0 = s / 2
    nr, na = int(c0) + 2, 720
    ring, hyp, kidx = _rim_grid(s, nr, na)
    cum = nat.rim_polar(alpha, pre, ring, nr, na)
    if cum is None:
        return None
    fill = []
    for r in range(nr):
        t = cum[4 * ((r + 1) * (na + 1) - 1):4 * (r + 1) * (na + 1)]
        fill.append(tuple(t[1 + c] / t[0] for c in range(3)) if t[0] > 0 else None)
    every = next((f for f in fill if f is not None), (128.0, 128.0, 128.0))
    for r in range(nr):
        if fill[r] is None:
            fill[r] = next((fill[q] for q in sorted(range(nr), key=lambda q: abs(q - r)) if fill[q] is not None), every)
    flat_fill = [c for f in fill for c in f]
    cut = c0 * BLUR_DISC_UV * clear_from / radius if clear_from else None
    out = []
    for pk, (deg, lift) in enumerate(zip(BLUR_PICTURE_DEG, BLUR_PICTURE_LIFT)):
        g = gain ** (pk / 3)
        half = round(deg / 360 * na / 2)
        img = nat.rim_image(alpha, pre, cum, nr, na, s, half, hyp, kidx, flat_fill, g, lift, cut, BLUR_STEP_FADE)
        if img is None:
            return None
        out.append(img)
    return out


def _rim_pictures_py(faces, sheet, sheet_size, radius, clear_from=None, gain=1.0):
    """rim_pictures in Python (the reference)."""
    n = BLUR_PICTURE * BLUR_SUPERSAMPLE
    zb = [math.inf] * (n * n)
    col = [None] * (n * n)
    for pts, m4, sw, uvs in faces:
        q = [blur_disc_uv(p[1], p[2], radius) for p in pts]
        xs = [c[0] * n for c in q]
        ys = [c[1] * n for c in q]
        a = [pts[1][k] - pts[0][k] for k in range(3)]
        b = [pts[2][k] - pts[0][k] for k in range(3)]
        nx, ny, nz = a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]
        ln = math.sqrt(nx * nx + ny * ny + nz * nz)
        if ln == 0:
            continue
        shade = 0.6 + 0.4 * abs(nx) / ln
        face = m4 in BLUR_FACE
        area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0])
        if abs(area) < 1e-12:
            continue
        x0, x1 = max(0, int(math.floor(min(xs)))), min(n - 1, int(math.ceil(max(xs))))
        y0, y1 = max(0, int(math.floor(min(ys)))), min(n - 1, int(math.ceil(max(ys))))
        flat = None if uvs is not None else (face, tuple(min(255, round(c * shade)) for c in sw[:3]))
        for j in range(y0, y1 + 1):
            py = j + 0.5
            for i in range(x0, x1 + 1):
                px = i + 0.5
                w0 = ((xs[1] - px) * (ys[2] - py) - (xs[2] - px) * (ys[1] - py)) / area
                w1 = ((xs[2] - px) * (ys[0] - py) - (xs[0] - px) * (ys[2] - py)) / area
                w2 = 1.0 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                d = w0 * pts[0][0] + w1 * pts[1][0] + w2 * pts[2][0]
                o = j * n + i
                if d >= zb[o]:
                    continue
                zb[o] = d
                if flat is not None:
                    col[o] = flat
                else:
                    u = w0 * uvs[0][0] + w1 * uvs[1][0] + w2 * uvs[2][0]
                    v = w0 * uvs[0][1] + w1 * uvs[1][1] + w2 * uvs[2][1]
                    t = (min(sheet_size - 1, max(0, int(v * sheet_size))) * sheet_size +
                         min(sheet_size - 1, max(0, int(u * sheet_size)))) * 4
                    col[o] = (face, tuple(min(255, round(sheet[t + c] * shade)) for c in range(3)))
    # the sharp picture: coverage and premultiplied colour per texel
    s, ss = BLUR_PICTURE, BLUR_SUPERSAMPLE
    alpha = [0.0] * (s * s)
    pre = [[0.0, 0.0, 0.0] for _ in range(s * s)]
    for j in range(s):
        for i in range(s):
            o = j * s + i
            acc = pre[o]
            k = 0
            for dj in range(ss):
                row = (j * ss + dj) * n + i * ss
                for di in range(ss):
                    c = col[row + di]
                    if c is not None and c[0]:
                        k += 1
                        acc[0] += c[1][0]
                        acc[1] += c[1][1]
                        acc[2] += c[1][2]
            alpha[o] = k / (ss * ss)
            if k:
                acc[0] /= ss * ss
                acc[1] /= ss * ss
                acc[2] /= ss * ss
    # angular averages on a polar grid (radius in texels, 720 steps a turn), prefix sums round each circle
    c0 = s / 2
    nr, na = int(c0) + 2, 720
    polar = []
    for r in range(nr):
        ring = []
        for k in range(na):
            th = 2 * math.pi * k / na
            i = min(s - 1, max(0, int(c0 + r * math.cos(th))))
            j = min(s - 1, max(0, int(c0 + r * math.sin(th))))
            o = j * s + i
            ring.append((alpha[o], pre[o][0], pre[o][1], pre[o][2]))
        cum = [(0.0, 0.0, 0.0, 0.0)]
        for v in ring:
            last = cum[-1]
            cum.append((last[0] + v[0], last[1] + v[1], last[2] + v[2], last[3] + v[3]))
        polar.append(cum)
    # each ring's mean colour where covered: the colour of uncovered texels (mips and filtering meet no black)
    fill = []
    for cum in polar:
        t = cum[-1]
        fill.append(tuple(t[1 + c] / t[0] for c in range(3)) if t[0] > 0 else None)
    every = next((f for f in fill if f is not None), (128.0, 128.0, 128.0))
    for r in range(nr):
        if fill[r] is None:
            fill[r] = next((fill[q] for q in sorted(range(nr), key=lambda q: abs(q - r)) if fill[q] is not None), every)
    out = []
    cut = c0 * BLUR_DISC_UV * clear_from / radius if clear_from else None    # texels from the centre
    for pk, (deg, lift) in enumerate(zip(BLUR_PICTURE_DEG, BLUR_PICTURE_LIFT)):
        g = gain ** (pk / 3)
        half = round(deg / 360 * na / 2)
        img = bytearray(s * s * 4)
        for j in range(s):
            for i in range(s):
                o = j * s + i
                dx, dy = i + 0.5 - c0, j + 0.5 - c0
                r = min(nr - 1, int(round(math.hypot(dx, dy))))
                if half == 0:
                    a, cr, cg, cb = alpha[o], pre[o][0], pre[o][1], pre[o][2]
                else:
                    k = int(round(math.atan2(dy, dx) / (2 * math.pi) * na)) % na
                    cum = polar[r]
                    lo, hi = k - half, k + half + 1
                    tot = [0.0, 0.0, 0.0, 0.0]
                    for a0, a1 in ((lo, hi),) if lo >= 0 and hi <= na else (
                            ((lo % na, na), (0, hi)) if lo < 0 else ((lo, na), (0, hi - na))):
                        for c in range(4):
                            tot[c] += cum[a1][c] - cum[a0][c]
                    m = 2 * half + 1
                    a, cr, cg, cb = tot[0] / m, tot[1] / m, tot[2] / m, tot[3] / m
                rgb = (cr / a, cg / a, cb / a) if a > 1e-6 else fill[r]
                if g != 1.0:
                    a = min(1.0, a * g)
                a = a + (1.0 - a) * lift
                if cut is not None:
                    a *= min(1.0, max(0.0, (cut - math.hypot(dx, dy)) / BLUR_STEP_FADE))
                img[o * 4:o * 4 + 4] = bytes((min(255, round(rgb[0])), min(255, round(rgb[1])), min(255, round(rgb[2])),
                                              min(255, round(a * 255))))
        out.append(bytes(img))
    return out


def crest_quad(tris, uvs, size, report):
    """(triangles, UV0 iterator) of a wheel badge mesh replaced by one square quad of side `size` about its centre, in its
    plane, the picture's u and v along the mesh's own (registry wheel_crest: a manual car's crest on the centre-lock nut,
    where the source's quad holds a strip of its symbols sheet)."""
    pts = [p for t in tris for p in t]
    c = tuple(sum(p[i] for p in pts) / len(pts) for i in range(3))
    (p0, p1, p2), (q0, q1, q2) = tris[0], uvs[0]
    e1, e2 = vsub(p1, p0), vsub(p2, p0)
    du1, du2, dv1, dv2 = q1[0] - q0[0], q2[0] - q0[0], q1[1] - q0[1], q2[1] - q0[1]
    det = du1 * dv2 - du2 * dv1
    gu0 = norm(tuple((e1[i] * dv2 - e2[i] * dv1) / det for i in range(3)))
    gv0 = norm(tuple((e2[i] * du1 - e1[i] * du2) / det for i in range(3)))
    fn = cross(e1, e2)
    # upright with the wheel at rest (the picture's v down the model's -y in the quad's plane), not mirrored against the
    # mesh's own UV frame (its strip of lettering sat at 45 degrees)
    nrm = norm(cross(gu0, gv0))
    gv = norm(vsub((0.0, -1.0, 0.0), tuple(nrm[i] * -nrm[1] for i in range(3))))
    gu = norm(cross(gv, nrm))
    if dot(cross(gu, gv), nrm) < 0:
        gu = tuple(-v for v in gu)

    def at(u, v):
        return tuple(c[i] + gu[i] * (u - 0.5) * size + gv[i] * (v - 0.5) * size for i in range(3))
    quad = [((0.0, 0.0), (1.0, 0.0), (1.0, 1.0)), ((0.0, 0.0), (1.0, 1.0), (0.0, 1.0))]
    out, new_uvs = [], []
    for q in quad:
        t = tuple(at(*uv) for uv in q)
        if dot(cross(vsub(t[1], t[0]), vsub(t[2], t[0])), fn) < 0:      # the mesh's own winding
            t, q = (t[0], t[2], t[1]), (q[0], q[2], q[1])
        out.append(t)
        new_uvs.append(q)
    report["wheel crest"] = f"one {size * 1000:.1f} mm quad (model units) about {tuple(round(v, 4) for v in c)}"
    return out, iter(new_uvs)


def emblem_uv_remap(tris, uvs, cfg, report):
    """(triangles, UV0 iterator) of a wheel badge mesh moved onto another part of its picture - registry "wheel_emblem_uv":
    {"material": the wheel material, "from": [u0, u1], "to": [u0, u1], "scale": s} (UV0's u, the picture's v kept), the quad
    widened across its u direction by the ranges' ratio so the letters keep their shape, then scaled by s about its centre
    (a port's centre-lock nuts: the
    symbols sheet's embossed lettering the source shows, the same row's shorter model name for it)."""
    (f0, f1), (t0, t1) = cfg["from"], cfg["to"]
    k = (t1 - t0) / (f1 - f0)
    sc = float(cfg.get("scale", 1.0))
    pts = [p for t in tris for p in t]
    c = tuple(sum(p[i] for p in pts) / len(pts) for i in range(3))
    # the u direction on the mesh: the first triangle's UV gradient
    (p0, p1, p2), (q0, q1, q2) = tris[0], uvs[0]
    e1, e2 = vsub(p1, p0), vsub(p2, p0)
    du1, du2, dv1, dv2 = q1[0] - q0[0], q2[0] - q0[0], q1[1] - q0[1], q2[1] - q0[1]
    det = du1 * dv2 - du2 * dv1
    g = norm(tuple((e1[i] * dv2 - e2[i] * dv1) / det for i in range(3)))
    out = []
    for t in tris:
        q = []
        for p in t:
            d = vsub(p, c)
            a = dot(d, g)
            q.append(tuple(c[i] + (d[i] + g[i] * a * (k - 1)) * sc for i in range(3)))
        out.append(tuple(q))
    new_uvs = [tuple((t0 + (u - f0) * k, v) for u, v in q) for q in uvs]
    report["wheel emblem"] = (f"{cfg['material']}: the picture's u {f0:.4f}-{f1:.4f} -> {t0:.4f}-{t1:.4f}, the quad x {k:.3f} "
                              f"across, x {sc:g} overall")
    return out, iter(new_uvs)


def build_wheel(src, lib, donor, media, report):
    """{file: bytes} of media\\wheels\\<MediaName>\\: FM2023's front wheel sized onto the donor's (its tyre and
    FM4's tyre placement fit), the donor's low-detail tyre at LOD1-5, FM4's head floats from the result.  With registry
    wheel_rear, also the source's rear wheel as a second model on the same sheet ("<MediaName>_rightside/..." in the
    dict: media\\wheels\\<MediaName>_rightside\\<medianame>_rightside.carbin, FM4's second wheel slot)."""
    tmpl = donor_wheel(donor)
    # the file is <media>_wheelLF.modelbin on the earlier cars, <media>_wheelLF_a.modelbin on the 2023 Lotus Emira; a
    # car can ship only a rear wheel file (<media>_wheelLR.modelbin), one template FM2023 sizes for both axles by its
    # rim-size morphs, as a car with only LF / RF files does: read when there is no front file
    found = []
    for pats in (("*wheellf.modelbin", "*wheellf_a.modelbin"), ("*wheellr.modelbin", "*wheellr_a.modelbin")):
        found = [(rel, data) for rel, data in modelbin.entries(str(src.zip), pats) if "__slod" not in rel.lower()]
        if found:
            break
    if not found:
        raise ConvError("no FM2023 wheel (scene/_library/scene/Wheels/*wheelLF.modelbin or *wheelLR.modelbin)")
    if "wheellr" in found[0][0].lower():
        report["wheel file"] = f"{found[0][0]} (no front wheel file: the one template serves both axles)"
    atlas = Atlas(ATLAS, ATLAS // CELLS)          # the wheel's own 512 sheet: 32-texel cells, the badge's picture
    tex = TexCache(lib, src.zip)
    if src.library_cfg:
        # registry library_textures: the composed pictures a wheel_crest may name
        tex.got.update(src.virtual_textures)
    if src.wheel_crest and src.wheel_crest.get("mono"):
        got = tex.get(src.wheel_crest["base"])
        if got is None:
            raise ConvError(f"registry wheel_crest: no picture {src.wheel_crest['base']}")
        tex.got[(CREST_MONO_TAG + src.wheel_crest["base"]).lower()] = crest_mono(got, src.wheel_crest["mono"]["levels"])
        report["wheel crest mono"] = "the crest by luminance: " + ", ".join(
            f"{lv} -> {tuple(c)}" for lv, c in src.wheel_crest["mono"]["levels"])
    front = _wheel_model(src, lib, donor, tmpl, found, atlas, tex, report)
    faces, disc_radius, step_from = front["faces"], front["disc_radius"], front["step_from"]
    rear = None
    if src.wheel_rear:
        # registry wheel_rear: the rear wheel file (FH5 and FM2023 name it *wheelLR; the RF / RR files are the mirrored
        # copies) on the front's sheet, allocated after the front so the front's cells and UVs stay where they were; its
        # own face map onto wheel_rear's mount_depth_m (the data file's rear rotor is not the rear hub's plane) and head
        # floats from its own geometry, which size the rear tyre and rim at run time
        rear_found = [(rel, d) for rel, d in modelbin.entries(str(src.zip), ("*wheellr.modelbin", "*wheellr_a.modelbin"))
                      if "__slod" not in rel.lower()]
        if not rear_found:
            raise ConvError("registry wheel_rear: the source has no rear wheel file (*wheelLR.modelbin)")
        if rear_found[0][0] == found[0][0]:
            raise ConvError("registry wheel_rear: the source's only wheel file is its rear one")
        if "mount_depth_m" not in src.wheel_rear:
            raise ConvError("registry wheel_rear: needs mount_depth_m (the rear hub plane, measured by hand)")
        cells, images = len(atlas.cells), len(atlas.images)
        rrep = Counter()
        rear = _wheel_model(src, lib, donor, tmpl, rear_found, atlas, tex, rrep, float(src.wheel_rear["mount_depth_m"]))
        for k, v in rrep.items():
            report[f"rear {k}"] = v
        report["rear wheel"] += (f"; on the front's sheet: {len(atlas.cells) - cells} more swatch cells, "
                                 f"{len(atlas.images) - images} more pictures; head floats against the front's: "
                                 + " ".join(f"{b - a:+.4f}" for a, b in zip(front["floats"], rear["floats"])))
    tex.close()
    img = atlas.rgba()
    full = model3car.write_xds_dxt5(img, ATLAS)
    half = model3car.write_xds_dxt5(model3car.downscale(img, ATLAS), ATLAS // 2)
    out = OrderedDict([(f"{media.lower()}.carbin", front["data"]), ("wheel_lod0.xds", full), ("wheel.xds", half)])
    if disc_radius > 0:
        # the rim pictures the blur_rim disc shows at speed (BLUR_PICTURE): the front's face; FM4 reads the front wheel's
        # folder for both axles' pictures and sheets, so a rear model shares them
        step = {} if step_from is None else {"clear_from": step_from, "gain": BLUR_SPOKE_GAIN}
        for k, pic in enumerate(rim_pictures(faces, img, ATLAS, disc_radius, **step)):
            out[f"wheel{k}.xds"] = model3car.write_xds_dxt5(pic, BLUR_PICTURE)
        report["wheel blur"] = (f"FM2023's blurRim / blurLip meshes on blur_rim / blur_lip (lip swatch "
                                f"{front['blur_lip_swatch']}); "
                                f"rim pictures wheel0..3 {BLUR_PICTURE} texels from {len(faces)} LOD0 face triangles, "
                                f"disc radius {disc_radius:.4f}, blurred {'/'.join(str(d) for d in BLUR_PICTURE_DEG)} deg")
    else:
        for k in range(4):
            out[f"wheel{k}.xds"] = half       # no blurRim meshes: no blur disc, the pictures unused
    if rear is not None:
        out[f"{media}_rightside/{media.lower()}_rightside.carbin"] = rear["data"]
    return out


def _wheel_model(src, lib, donor, tmpl, found, atlas, tex, report, mount_override=None):
    """{"data": carbin bytes, "faces": LOD0 face triangles, "disc_radius", "step_from", "floats": head floats,
    "blur_lip_swatch"}: one source wheel file (found: [(name, modelbin bytes)]) as an FM4 wheel model on the shared sheet
    (build_wheel).  mount_override: the hub's mounting plane depth (registry wheel_rear's mount_depth_m), else the front's
    rules."""
    head = struct.unpack_from(">12f", tmpl.head, 0x18)
    x0, x1, radius = head[0], head[2], head[8]
    width, s = x1 - x0, radius / FM23_WHEEL_RADIUS
    md = modelbin.Model(found[0][1])
    if src.reader is not None and hasattr(src.reader, "wheel_model"):
        # an FH5 wheel's merged spinning-wheel stand-in split back into blurLip / blurRim (fh5src.Reader.wheel_model)
        md = src.reader.wheel_model(md)
    mats = {mid: lib.resolve(name, md.material_data[mid]) for mid, name in md.materials.items()}
    wheel_roles(md, mats, report)
    if src.wheel_stickers:
        # registry wheel_stickers: a livery sticker keeps its picture under its own parameter (the Jesko's spoke
        # "Koenigsegg", wheel_badge3: koe_emblem_008); read as a badge's base it becomes a wheel_emblem picture (taken by
        # name, "badge", it was a plain chrome_rim quad)
        for mid, m in list(mats.items()):
            if livery_sticker(m) and m.eff.get(PARAM_STICKER_TEXTURE, (None, None))[0] == 6:
                eff = dict(m.eff)
                eff[modelbin.PARAM_BASE_TEXTURE] = eff[PARAM_STICKER_TEXTURE]
                tint = eff.get(WHEEL_STICKER_TINT, (None, None))
                pic = tex.get(eff[PARAM_STICKER_TEXTURE][1])
                mk = tex.get(eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
                weave_cfg_ = src.wheel_carbon_weave
                if tint[0] == 1 and pic is not None and mk is not None and weave_cfg_:
                    # its own tint (linear; the Jesko's 0.79: light grey lettering) in its mask's shape (red), over the
                    # carbon's mean tone and opaque: FM2023 shows the letters on bare carbon, the spoke's white insert
                    # stopping under them (cut out, the insert would show between the letters)
                    rgb = [round(_srgb(min(1.0, v))) for v in tint[1][:3]]
                    lo, hi = weave_cfg_["rgb"][0], weave_cfg_["rgb"][1]
                    ground = [round(255 * ((((a / 255) ** 2.2 + (b / 255) ** 2.2) / 2) ** (1 / 2.2))) for a, b in zip(lo, hi)]
                    w_, h_ = pic[0], pic[1]
                    out_ = bytearray(w_ * h_ * 4)
                    for j in range(h_):
                        for i in range(w_):
                            a = mk[2][((j * mk[1] // h_) * mk[0] + i * mk[0] // w_) * 4] / 255.0
                            o = (j * w_ + i) * 4
                            out_[o:o + 4] = bytes([round(ground[k] + a * (rgb[k] - ground[k])) for k in range(3)] + [255])
                    key = f"stickertint:{bytes(rgb).hex()}:{eff[PARAM_STICKER_TEXTURE][1]}"
                    tex.got[key.lower()] = (w_, h_, bytes(out_))
                    eff[modelbin.PARAM_BASE_TEXTURE] = (6, key)
                    eff.pop(PARAM_ALPHA_TEXTURE, None)
                mats[mid] = Mat(m.name, m.base, m.shader, m.family, m.colour, eff)
    if src.wheel_crest:
        # registry wheel_crest {"material": the centre-lock nut's emblem, "base": a library picture, "alpha": its mask, "size":
        # the square quad's side (the wheel model's units), "why"}: another picture on the nut (a manual car's coloured
        # Porsche crest where the RS has its embossed "RS"), the emblem's quad squared about its centre (crest_quad)
        cr = src.wheel_crest
        # "mono": {"levels": [[luma, [r, g, b]], ...]} - the picture recoloured by its luminance (CREST_MONO_TAG,
        # crest_mono: a manual car's silver-and-black crest drawn from FM2023's coloured one at build time)
        crest_base = (CREST_MONO_TAG + cr["base"]) if cr.get("mono") else cr["base"]
        for mid, m in list(mats.items()):
            if m.name.lower() == cr["material"].lower():
                mats[mid] = Mat(m.name, m.base, m.shader, m.family, m.colour,
                                {modelbin.PARAM_BASE_TEXTURE: (6, crest_base), PARAM_ALPHA_TEXTURE: (6, cr["alpha"])})
    if src.wheel_paint:
        # registry wheel_paint: the 2021 AMG ONE's wheel is gloss-black spokes with carbon
        # inserts between them (`detail2`), near black alike in FM2023. The inserts had FM4's
        # `inner_rim` at its default (30, 30, 30), the spokes FM2023's paint (58, 57, 57) on
        # `rim` - lighter grey spokes than the inserts: both on `rim` in the one colour
        wp = []
        for mid, m in list(mats.items()):
            if m.family in ("wheelpaint", "carbon"):
                mats[mid] = Mat(m.name if m.family == "wheelpaint" else "rim", m.base, m.shader, "wheelpaint",
                                src.wheel_paint, m.eff)
                wp.append(m.name)
        report["wheel paint"] = f"registry wheel_paint {src.wheel_paint}: " + ", ".join(sorted(wp))
    # registry wheel_paint_mix: each wheel-paint surface in its own instance's colour,
    # FM2023's paint mix (PAINT_MIX) of its base and second colour, not the two colours' mean
    # (resolve's). A diamond-turned wheel's surfaces share one paint and differ only in the
    # mix: the body 0.464, the turned faces (`rim3`) 1.0, the lip 0.7 - all one silver by the
    # mean. Registry wheel_colours {material: [r, g, b]} sets a surface by hand over that
    if src.wheel_paint_mix or src.wheel_colours:
        set_ = []
        for mid, m in list(mats.items()):
            if m.family != "wheelpaint":
                continue
            col = m.colour
            pb, pf = m.eff.get(PAINT_BASE, (None, None))[1], m.eff.get(PAINT_FLAKE, (None, None))[1]
            pw = m.eff.get(PAINT_MIX, (None, None))[1]
            if src.wheel_paint_mix and pb and pf and isinstance(pw, float):
                col = tuple(round(_srgb(min(1.0, (1 - pw) * pb[k] + pw * pf[k]))) for k in range(3))
            col = tuple(src.wheel_colours.get(m.name.lower(), col))
            if col != m.colour:
                mats[mid] = Mat(m.name, m.base, m.shader, m.family, col, m.eff)
                set_.append(f"{m.name} {m.colour} -> {col}")
        report["wheel paint mix"] = "; ".join(set_) or "no change"
    # registry wheel_paint_materials {FM2023 wheel material: [r, g, b]}: a bare-metal piece
    # of a painted wheel drawn on FM4's `rim` in that colour, as FM4's own wheels keep the
    # face and its lip. A mid-engined V8 coupe's silver lip is a ring of sandblasted
    # aluminium named `valve_stem` round the rim's edge: by family it fell to `inner_rim`,
    # which FM4 lights as the barrel's inside, and the lip drew dark. Unset, no wheel changes
    if src.wheel_paint_materials:
        set_ = []
        for mid, m in list(mats.items()):
            col = src.wheel_paint_materials.get(m.name.lower())
            if col is not None:
                mats[mid] = Mat(m.name, m.base, m.shader, "wheelpaint", tuple(col)[:3], m.eff)
                set_.append(f"{m.name} ({m.family}, {m.colour}) -> rim {tuple(col)[:3]}")
        report["wheel paint materials"] = "; ".join(set_) or "none found"
    # the painted face: FM2023's `rim` when it is wheel paint (the NSX, the Cayman GTS after wheel_roles), else the
    # wheel-paint mesh with the most LOD0 triangles (the 2017 Alpine A110's `rim2`; its `rim` is bare aluminium, the
    # spokes' machined faces).  The barrel takes the face's paint: the A110's took its `rim`'s aluminium (228) and the
    # wheel's insides drew bright
    tri_count = Counter()
    for m in md.meshes:
        if "0" in m["levels"] and "S" not in m["levels"]:
            tri_count[m["material"]] += sum(1 for _ in md.triangles(m))
    painted = [mid for mid, m in mats.items() if m.family == "wheelpaint"
               and m.name.lower() not in ("lip", "lug", "hub") + WHEEL_BARREL and "badge" not in m.name.lower()]
    face_paint = next((mats[mid] for mid in painted if mats[mid].name.lower() == "rim"), None) or \
        (mats[max(painted, key=lambda mid: tri_count[mid])] if painted else None)
    rim_colour = (face_paint.colour if face_paint is not None and face_paint.colour else
                  next((m.colour for m in mats.values() if m.name.lower() == "rim" and m.colour), RIM_SILVER[:3]))
    report["wheel colours"] = ", ".join(f"{m.name} {m.colour}" for m in mats.values() if m.family == "wheelpaint")
    # registry wheel_carbon_weave (WHEEL_WEAVE_TEXELS): its carbon materials on `rim` over one woven picture; unset, no change
    weave_cfg = src.wheel_carbon_weave
    weave_names = {n.lower() for n in weave_cfg["materials"]} if weave_cfg else set()
    weave_rgb = [tuple(int(v) for v in c[:3]) for c in weave_cfg["rgb"]] if weave_cfg else None
    weave_swatch = (tuple((a + b) // 2 for a, b in zip(*weave_rgb)) + (0,)) if weave_cfg else None

    def weave_of(mat):
        return bool(weave_cfg) and mat.name.lower() in weave_names and mat.family == "carbon"
    weave_r = max((math.hypot(p[1], p[2]) for m in md.meshes if "0" in m["levels"]
                   and weave_of(mats.get(m["material"]) or Mat("?")) for tri in md.triangles(m) for p in tri),
                  default=FM23_WHEEL_RADIUS) if weave_cfg else None

    def weave_picture():
        # FM4's carbon tile (a 2 x 2 checker of tows, carbon_body_sheet's), "tow_texels" texels a tow: the two tones
        # alternating tow by tow, each tow shaded across its width by "shade" (its middle full, its edges darker by that
        # part, in linear light: the round of the tow the body's weave gets from carbonFiberNormal), alpha "alpha" (0: the
        # rim shader's sheen and tint, 255: neither)
        n_ = int(weave_cfg.get("texels", WHEEL_WEAVE_TEXELS))
        tt = max(1, int(weave_cfg.get("tow_texels", 1)))
        # a repeating picture ("tile_src") one texel wider and taller, its last column and row its first again: the sheet's
        # UVs run over texel centres, so 0..1 then spans exactly one repeat
        period, n_ = n_, n_ + (1 if weave_cfg.get("tile_src") else 0)
        shade = float(weave_cfg.get("shade", 0.0))
        a_ = bytes((int(weave_cfg.get("alpha", 0)),))
        lin = [tuple((c / 255.0) ** 2.2 for c in rgb) for rgb in weave_rgb]
        rows = []
        for y_ in range(n_):
            row = bytearray()
            y = y_ % period
            for x_ in range(n_):
                x = x_ % period
                if weave_cfg.get("pattern") == "twill":
                    # a 2/2 twill (FM2023's: diagonal steps of two tows over, two under; "tile_src" pictures repeat it)
                    k = 0 if (x // tt - y // tt) % 4 < 2 else 1
                else:
                    k = (x // tt + y // tt) % 2
                t = ((y % tt if k == 0 else x % tt) + 0.5) / tt
                f = 1.0 - shade * (2.0 * t - 1.0) ** 2
                row += bytes(min(255, round(255.0 * (c * f) ** (1 / 2.2))) for c in lin[k]) + a_
            rows.append(bytes(row))
        return n_, n_, b"".join(rows)

    def weave_uvs(tris_):
        # flat along the axle: the disc of radius weave_r onto the picture
        return iter([tuple((0.5 + p[1] / (2 * weave_r), 0.5 + p[2] / (2 * weave_r)) for p in tri) for tri in tris_])

    def weave_split(tris_):
        """([triangle], iter of picture UVs) of a carbon mesh for a repeating weave picture (registry "tile_src": one
        picture repeat in the source wheel's units, mapped flat along the axle): each triangle cut on the repeats' grid
        lines (Sutherland-Hodgman, a shared edge cut at the same point from both sides) and each piece's UVs taken
        within its own repeat - a fine weave stays sharp close up, where one picture over the disc cannot."""
        T = float(weave_cfg["tile_src"])

        def cut(a, b, axis, at):
            # the point on edge a-b where coordinate `axis` of its tile position equals `at`, from the edge's ends in a
            # fixed order so both triangles sharing the edge get the same point
            if a > b:
                a, b = b, a
            t = (at - a[1][axis]) / (b[1][axis] - a[1][axis])
            return (tuple(a[0][k] + t * (b[0][k] - a[0][k]) for k in range(3)),
                    tuple(a[1][k] + t * (b[1][k] - a[1][k]) for k in range(2)))

        def cut_from(a, b, axis, at):
            # cut() with each end's weights over its source triangle's corners carried along (the same t)
            if a > b:
                a, b = b, a
            t = (at - a[1][axis]) / (b[1][axis] - a[1][axis])
            return (tuple(a[0][k] + t * (b[0][k] - a[0][k]) for k in range(3)),
                    tuple(a[1][k] + t * (b[1][k] - a[1][k]) for k in range(2)),
                    tuple(a[2][k] + t * (b[2][k] - a[2][k]) for k in range(3)))

        def clip(poly, axis, at, keep_above):
            out = []
            cut_ = cut_from if poly and len(poly[0]) > 2 else cut
            for i, cur in enumerate(poly):
                prev = poly[i - 1]
                ci, pi = (cur[1][axis] >= at) == keep_above, (prev[1][axis] >= at) == keep_above
                if ci:
                    if not pi:
                        out.append(cut_(prev, cur, axis, at))
                    out.append(cur)
                elif pi:
                    out.append(cut_(prev, cur, axis, at))
            return out
        out_t, out_uv, out_from = [], [], []
        smooth = bool(weave_cfg.get("smooth_normals"))
        for n_tri, tri in enumerate(tris_):
            poly = [(tuple(p), (p[1] / T, p[2] / T)) for p in tri]
            if smooth:
                # registry wheel_carbon_weave "smooth_normals": each corner's weights over the source triangle's corners,
                # so a cut corner inside it takes the smoothed normals' blend (weave_normals), not the face's own
                poly = [q + (tuple(1.0 if k == c else 0.0 for k in range(3)),) for c, q in enumerate(poly)]
            us, vs = [q[1][0] for q in poly], [q[1][1] for q in poly]
            for i in range(math.floor(min(us)), math.ceil(max(us))):
                col = clip(clip(poly, 0, i, True), 0, i + 1, False)
                if len(col) < 3:
                    continue
                for j in range(math.floor(min(vs)), math.ceil(max(vs))):
                    piece = clip(clip(col, 1, j, True), 1, j + 1, False)
                    for k in range(1, len(piece) - 1):
                        tri3 = (piece[0], piece[k], piece[k + 1])
                        a = [tri3[1][0][c] - tri3[0][0][c] for c in range(3)]
                        b = [tri3[2][0][c] - tri3[0][0][c] for c in range(3)]
                        if (a[1] * b[2] - a[2] * b[1]) ** 2 + (a[2] * b[0] - a[0] * b[2]) ** 2 + (a[0] * b[1] - a[1] * b[0]) ** 2 < 1e-20:
                            continue
                        out_t.append(tuple(q[0] for q in tri3))
                        out_uv.append(tuple((min(1.0, max(0.0, q[1][0] - i)), min(1.0, max(0.0, q[1][1] - j))) for q in tri3))
                        if smooth:
                            out_from.append((n_tri, tuple(q[2] for q in tri3)))
        return out_t, iter(out_uv), out_from

    def weave_normals(tris_, src_tris, froms, xm_, sc_, mat_):
        """Registry wheel_carbon_weave "smooth_normals": the cut weave pieces' normals blended from their source triangle's
        smoothed corner normals (the source mesh smoothed uncut, as an uncut mesh is).  Smoothing the pieces themselves gave
        every corner inside a source triangle that triangle's flat normal beside its smoothed corners: on curved spoke
        inserts a crumpled, faceted shading (a V12 hypercar's carbon wheel blades)."""
        parents = []
        for tri in src_tris:
            p = [(xm_(x), y * sc_, -z * sc_) for x, y, z in tri]
            parents.append(Tri((p[0], p[2], p[1]), mat_))
        smooth_normals_subset(parents, parents)
        for t, (pi, ws) in zip(tris_, froms):
            pn = parents[pi].n
            src_n = (pn[0], pn[2], pn[1])                 # the parent's corners back in the source's order
            ns = [norm(tuple(sum(w[k] * src_n[k][i] for k in range(3)) for i in range(3))) or t.fn or (0.0, 1.0, 0.0)
                  for w in ws]
            t.n = [ns[0], ns[2], ns[1]]                   # the piece's Tri holds its corners as (0, 2, 1)
    if weave_cfg:
        report["wheel carbon weave"] = (f"{', '.join(sorted(m.name for m in mats.values() if weave_of(m)))} on rim: FM4's "
                                        f"carbon tile {int(weave_cfg.get('texels', WHEEL_WEAVE_TEXELS))} texels across r "
                                        f"{weave_r:.4f}, {int(weave_cfg.get('tow_texels', 1))} a tow, tones "
                                        f"{weave_rgb[0]} / {weave_rgb[1]}, shade {float(weave_cfg.get('shade', 0.0)):g}, "
                                        f"alpha {int(weave_cfg.get('alpha', 0))}")
    # Depth (x): FM2023 sizes the face apart from the radius. The hub's back (the
    # face's deepest point) bolts against the rotor's hat: FM2023 places the left-front
    # rotor that far inboard of the wheel's outer face (the car data file's transforms:
    # 0.0925 m). One continuous map: outer face to the hub's back onto 0 .. that depth,
    # then on to the barrel's inner edge (x 1.0) at the donor's width. (Scaling the
    # face with the radius, 1.9x, put the spokes 14 cm deep over the brakes; scaling
    # face and barrel apart opened a seam between the spokes and the rim) Blackhole
    # meshes are left out of the face: a wire wheel can have a dark `hub` tube along
    # the whole barrel (x 0.002-0.992), which taken for the face squeezed the spokes
    # into 8 mm Points past WHEEL_FACE_LIMIT are the barrel's whatever the mesh: the
    # 2021 AMG ONE's `hub` is its hub disc (x 0.123), the spokes' back and the barrel's
    # inner edge (x 1.0) in one mesh; taken whole it made the face depth 1.0, the
    # spokes 8 mm deep with the hub just behind them and the barrel 14 cm wide of 23
    face_depth = max((p[0] for m in md.meshes if "0" in m["levels"]
                      and (mats.get(m["material"]) or Mat("?")).name.lower() not in WHEEL_BARREL
                      and (mats.get(m["material"]) or Mat("?")).family not in ("blur", "blackhole")
                      for tri in md.triangles(m) for p in tri if p[0] < WHEEL_FACE_LIMIT), default=FM23_WHEEL_RADIUS)
    lf = src.corners().get("LF", {})
    if mount_override is not None:
        # registry wheel_rear mount_depth_m: the rear wheel's own hub plane (set by hand: FM2023 places rear wheels with a
        # run-time offset, so the data file's rear rotor is no measure of the rear hub)
        mount_depth = mount_override
    elif src.wheel_mount_depth is not None:
        # registry wheel_mount_depth_m: the hub's mounting plane behind the wheel's outer face, where the rotor's origin is
        # not its hat face (a centre-lock car whose rotor file starts 1.7 cm in, its disc 5 cm deeper: the 9.8 cm face
        # was squeezed into 1.7 cm, "wheels are too flat")
        mount_depth = float(src.wheel_mount_depth)
    elif "wheel" in lf and "rotor" in lf:
        mount_depth = abs(lf["rotor"][1][3][0] - lf["wheel"][1][3][0])
    else:
        mount_depth = 0.07
    if src.brakes_inboard and src.wheel_mount_depth is None and mount_override is None:
        # registry brakes_inboard_m: the rotor hat, and so the hub's mounting plane,
        # that much deeper (build_brakes): the front calliper's outer face had sat
        # 1.3 cm inside the tyre's face, leaving the spokes no depth to dish
        mount_depth += src.brakes_inboard

    def xmap(t):
        if t <= face_depth:
            return x0 + t * mount_depth / face_depth
        return x0 + mount_depth + (t - face_depth) * (width - mount_depth) / (1.0 - face_depth)
    # registry wheel_nut_flush: a centre-lock nut modelled in front of the lip's plane (5.3 mm on a
    # staggered car's wheel, and FM4 widens the wheel with the tyre: 1.7 cm proud on its 305 rear)
    # set back so its front meets the plane: every non-blur mesh lying wholly inside WHEEL_NUT_RADIUS
    # of the lip moves back by the nut's protrusion, the rest of the wheel unchanged
    nut_meshes, nut_back = set(), 0.0
    if src.wheel_nut_flush:
        for mi_, m_ in enumerate(md.meshes):
            if (mats.get(m_["material"]) or Mat("?")).family in ("blur", "blackhole"):
                continue
            pts_ = [p for tri in md.triangles(m_) for p in tri]
            if pts_ and max(math.hypot(p[1], p[2]) for p in pts_) <= WHEEL_NUT_RADIUS * FM23_WHEEL_RADIUS:
                nut_meshes.add(mi_)
                if "0" in m_["levels"]:
                    nut_back = max(nut_back, -min(p[0] for p in pts_))
        report["wheel nut set back"] = (f"{len(nut_meshes)} meshes inside {WHEEL_NUT_RADIUS} of the lip moved "
                                        f"{nut_back * 1000:.1f} mm back to the lip's plane")
    # FM4 lays its tyre from the `black` ring's outer edge (head float 0).  A ring right behind the lip (the NSX's, the AMG
    # ONE's) keeps xmap.  One set back from it (the 2023 Lotus Emira's: x 0.0052-0.0103 behind a flat lip at x 0, a
    # 1 mm gap at the barrel's scale) took the face's stretch to the rotor hat, 1.96 x: the tyre began 1 cm inboard of
    # the lip, which stood out past it.  That ring
    # starts at the lip's front, as the 2017 Alpine A110's own ring (wheel_black_ring), its depth at the barrel's scale.
    def lod0_x(name):
        return [p[0] for m in md.meshes if "0" in m["levels"]
                and (mats.get(m["material"]) or Mat("?")).name.lower() == name for tri in md.triangles(m) for p in tri]
    lip_xs, ring_xs = lod0_x("lip"), lod0_x("black")
    ring_from = min(ring_xs) if lip_xs and ring_xs and min(ring_xs) - max(lip_xs) > WHEEL_RING_SET_BACK else None
    ring_at = xmap(min(lip_xs)) if ring_from is not None else None

    def ring_x(t):
        return ring_at + (t - ring_from) * width
    if ring_from is not None:
        report["wheel tyre ring"] = (f"FM2023's `black` x {min(ring_xs):.4f}..{max(ring_xs):.4f} behind the lip's "
                                     f"{max(lip_xs):.4f}: moved to the lip's front, x {ring_at:.4f}..{ring_x(max(ring_xs)):.4f}")
    pieces = Pieces()
    counts = Counter()
    # LOD0 at FM4's 14-inch template base (morphed per axle at run time, template_morph below); LOD1-5 at
    # the donor's real size, as FM4's own template wheels keep one size at distance (the SLS AMG's LOD1 rim
    # 0.2605 m, the CCX's 0.2508).  (A real-scale LOD0 at the donor's 19 inches drew the 20-inch rear wheel
    # 19-inch, low in its arch: the NSX's rear wheel centre is 2.2 cm higher than the front.)
    s0 = LIP_14 / FM23_WHEEL_RADIUS
    lip_is_barrel = not {m.name.lower() for m in mats.values()} & {"outer_rim", "black"}
    if lip_is_barrel:
        report["wheel barrel"] = ("no outer_rim / black: FM2023's lip in FM4's rim, its barrel FM4's outer_rim (LOD0) / "
                                  "inner_rim (LOD1-5), a wheel_black ring at the lip's edge")
    # An unpainted metal wheel (its `rim` of FM2023's metal family: a polished wire wheel; the NSX's is
    # wheel paint): its spokes, lip and barrel take the donor wheel's own texels for those FM4 materials,
    # as FM4 stores polished metal (dark, the shader reflecting); FM2023's bright 228 grey drew them flat
    # silver (FM2023 shows dark polished spokes and a chrome lip) A painted wheel with bare-metal pieces
    # (the A110's machined spoke faces in `rim`) keeps its paint: only its metal takes the donor's
    # polished texel (the A110's painted face and lip had drawn at the donor's light 167 grey).
    polished = {}
    polished_families = ("metal", "chrome") if face_paint is not None else ("metal", "chrome", "wheelpaint")
    if any(m.name.lower() == "rim" and m.family in ("metal", "chrome") for m in mats.values()):
        polished = {k: v for k, v in donor_wheel_texels(donor).items() if k in ("rim", "outer_rim", "inner_rim")}
        # registry wheel_metal_colours {FM4 material: [r, g, b]}: a painted wheel's bare-metal
        # pieces brighter than the donor's polished texel. The W16 hypercar's black spokes
        # have machined aluminium faces (FM2023's `rim`, 228 grey); at the Veyron's polished
        # 192 FM4's shader drew them near black, the estate's turned faces at 238 read bright
        for k, v in src.wheel_metal_colours.items():
            if k in polished:
                polished[k] = tuple(v)[:3] + (0,)
        if polished:
            report["wheel metals"] = ("the donor wheel's texels: " + ", ".join(f"{k} {v}" for k, v in polished.items()) +
                                      ("" if face_paint is None else f" (metal only; the paint {face_paint.name}'s "
                                       f"{face_paint.colour} on the face, lip and barrel)"))
    ring = (src.wheel_crest or {}).get("ring")

    def picture_kind(mat, m):
        """"knockoff" / "emblem" / "label": the picture a wheel mesh's material takes on `wheel_emblem`, else None."""
        if md.triangle_uvs(m, 0) is None:
            return None
        if src.wheel_crest and mat.name.lower() == src.wheel_crest["material"].lower():
            return "emblem"                          # registry wheel_crest: the crest's own picture
        if ring and mat.name.lower() == ring["material"].lower():
            return "ring"                            # registry wheel_crest ring: the nut's lettered ring, cropped
        if wheel_badge(mat):
            # lettering in its base picture's alpha (the 2021 AMG ONE's
            # three "ROTATION" arcs, mer_emblem_001; as a knockoff, whose
            # picture is in the normal map, they drew solid white strips)
            base = tex.get(mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1])
            if base is not None and sum(base[2][3::4]) / (base[0] * base[1]) < 128:
                return "lettering"
            return "knockoff"
        if badge_decal(mat) and emblem_picture(tex, mat, 8, mask_only=src.wheel_tint_badges) is not None:
            return "relief" if emblem_flat(tex, mat) else "emblem"
        if (decal_kind(mat) == "label" and "\\label\\" in mat.base.lower()
                and emblem_picture(tex, mat, 8) is not None):
            return "label"
        if src.wheel_rivets and rivet_parts(tex, mat) is not None:
            return "rivet"
        if (src.wheel_embossed_badges and PARAM_NORMAL_TEXTURE in mat.eff and PARAM_ALPHA_TEXTURE in mat.eff
                and tex.get(mat.eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]) is None   # none or a flat one
                and tex.get(mat.eff[PARAM_ALPHA_TEXTURE][1]) is not None
                and tex.get(mat.eff[PARAM_NORMAL_TEXTURE][1]) is not None):
            return "embossed"
        return None

    def rivet_parts(tex, mat):
        """(normal map, alpha mask) of a wheel rivet (`detail\\screw_metallic_ch1` with both: the 2021 AMG ONE's three
        round recesses round its centre badge, rivet_003), else None.  Drawn flat on `chrome_rim` they were three
        bright squares."""
        if "\\detail\\screw" not in mat.base.lower():
            return None
        nrm = tex.get(mat.eff.get(PARAM_NORMAL_TEXTURE, (None, None))[1])
        mk = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1])
        return (nrm, mk) if nrm is not None and mk is not None else None
    # The sheet's free half (512 x 256) takes two WHEEL_PICTURE pictures; a wheel with more (the 2021 AMG ONE's
    # centre-lock wheel: a centre badge, a ring emblem round the spokes' roots, an emblem by the lip) takes them at
    # WHEEL_PICTURE_SMALL, eight to the half.  Every earlier wheel has two at most, so it is built as before
    pictured = {mat.name for m in md.meshes for mat in [mats.get(m["material"]) or Mat("?")]
                if {l for l in m["levels"] if l in "012345"}
                and wheel_material(mat, rim_colour, lip_is_barrel) is not None and picture_kind(mat, m)}
    psize = WHEEL_PICTURE if len(pictured) <= 2 else WHEEL_PICTURE_SMALL
    if src.wheel_picture_size:
        psize = int(src.wheel_picture_size)        # registry wheel_picture_size (room for a weave picture beside them)
    if psize != WHEEL_PICTURE:
        report["wheel pictures"] = f"{len(pictured)} ({', '.join(sorted(pictured))}) at {psize} texels"
    # The spinning-wheel stand-ins (BLUR_PICTURE): FM2023's blurLip meshes on FM4's `blur_lip` in the lip's own swatch
    # (its cell: the sheet stays as it was), its blurRim meshes on `blur_rim` mapped onto the rim pictures
    def is_blur_lip(mat):
        return mat.name.lower() == "blur_lip" or "wheelblur_lip" in mat.base.lower()

    def role(mat):
        if weave_of(mat):
            return "rim", weave_swatch
        got = wheel_material(mat, rim_colour, lip_is_barrel)
        if got is not None and got[0] in polished and mat.family in polished_families:
            got = (got[0], polished[got[0]])
        return got
    # registry wheel_lip_material: the material that is the wheel's lip when FM2023's `lip` is something else (a mid-engined
    # V8 coupe's `lip` is a gunmetal ring at the hub, its lip `valve_stem`): the spinning lip's swatch (blur_lip) is its
    lip_mat = next((mt for mt in mats.values() if mt.name.lower() == src.wheel_lip_material), None)
    lip_role = (role(lip_mat) if lip_mat is not None else None) or (role(face_paint) if face_paint is not None else None)
    blur_lip_swatch = lip_role[1] if lip_role is not None else RIM_SILVER[:3] + (0,)
    disc_radius = max((math.hypot(p[1], p[2]) for m in md.meshes
                       if {l for l in m["levels"] if l in "012345"}
                       and (mats.get(m["material"]) or Mat("?")).family == "blur"
                       and not is_blur_lip(mats.get(m["material"]) or Mat("?"))
                       for tri in md.triangles(m) for p in tri), default=0.0)
    # the outer step (BLUR_STEP_FADE): the blurLip's LOD0 inner and outer radii
    lip_radii = [math.hypot(p[1], p[2]) for m in md.meshes if "0" in m["levels"]
                 and is_blur_lip(mats.get(m["material"]) or Mat("?")) for tri in md.triangles(m) for p in tri]
    step_from = min(lip_radii) if lip_radii and disc_radius > 0 and 0.5 * disc_radius < min(lip_radii) < disc_radius \
        else None
    step_lips = []                                 # its blurLip meshes, put once the face's swatches are known
    faces = []                                     # the LOD0 face for the pictures: (points, FM4 material, swatch, uv)
    weave_faces = set()                            # of them, the woven carbon's (registry wheel_carbon_weave)
    for mi, m in enumerate(md.meshes):
        lv = {int(l) for l in m["levels"] if l in "012345"}
        mat = mats.get(m["material"]) or Mat("?")
        got = wheel_material(mat, rim_colour, lip_is_barrel) if lv else None
        badge = None
        disc = False
        if lv and mat.family == "blur":
            if is_blur_lip(mat):
                got = ("blur_lip", blur_lip_swatch)
                if step_from is not None:
                    step_lips.append((mi, m, mat, lv))
                    continue
            elif disc_radius > 0:
                got, disc = ("blur_rim", (255, 255, 255, 0)), True
        kind = picture_kind(mat, m) if got is not None and mat.family != "blur" else None
        if kind == "ring":
            # registry wheel_crest "ring": {"material", "rgb": the lettering's
            # colour, "turn_deg": the ring turned about the wheel's axis} - only
            # the part of the picture the ring uses, at the wheel picture's size
            # (unreadable), in one colour, alpha the picture's (its letters)
            q = [c for t in md.triangle_uvs(m, 0) for c in t]
            box = (max(0.0, min(c[0] for c in q)), min(1.0, max(c[0] for c in q)),
                   max(0.0, min(c[1] for c in q)), min(1.0, max(c[1] for c in q)))
            over = atlas.image(("wheel ring", mat.name),
                               lambda mat=mat, box=box: ring_picture(tex, mat, box, psize, ring.get("rgb", (255, 255, 255))))

            def badge(u, v, over=over, box=box):
                return over((u - box[0]) / (box[1] - box[0]), (v - box[2]) / (box[3] - box[2]))
            got = ("wheel_emblem", (255, 255, 255, 255))
            report["wheel crest ring"] = (f"{mat.name}: its picture's u {box[0]:.3f}-{box[1]:.3f} v {box[2]:.3f}-{box[3]:.3f} at "
                                          f"{psize} texels in {tuple(ring.get('rgb', (255, 255, 255)))}, turned "
                                          f"{float(ring.get('turn_deg', 0.0)):g} degrees")
        elif kind == "lettering":
            # only the part of the picture the mesh uses, at twice the width: lettering needs the texels
            q = [c for t in md.triangle_uvs(m, 0) for c in t]
            box = (max(0.0, min(c[0] for c in q)), min(1.0, max(c[0] for c in q)),
                   max(0.0, min(c[1] for c in q)), min(1.0, max(c[1] for c in q)))
            over = atlas.image(("wheel lettering", mat.name),
                               lambda mat=mat, box=box: lettering_picture(tex, mat, box, psize * 2))

            def badge(u, v, over=over, box=box):
                return over((u - box[0]) / (box[1] - box[0]), (v - box[2]) / (box[3] - box[2]))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "knockoff":
            # registry wheel_badge_masks: the lettering cut out by the badge's alpha mask (a lip
            # badge whose base is flat white, the name only in its mask and normal map: drawn whole
            # it was a grey plate on the rim); without it the knock-offs' pictures stay as frozen
            mask = tex.get(mat.eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1]) if src.wheel_badge_masks else None
            badge = atlas.image(("wheel badge", mat.name),
                                lambda mat=mat, mask=mask: knockoff_picture(tex, mat, psize, mask=mask))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "relief":
            # a centre cap whose design is raised only in its normal map (relief_picture)
            badge = atlas.image(("wheel relief", mat.name), lambda mat=mat: relief_picture(tex, mat, psize))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "emblem":
            # a centre cap with its own picture (the Cayman GTS's crest)
            badge = atlas.image(("wheel emblem", mat.name),
                                lambda mat=mat: emblem_picture(tex, mat, psize, mask_only=src.wheel_tint_badges))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "label":
            # lettering on the wheel (the A110's ALPINE on its lip:
            # label_metallic_ch1, alpine_002's mask in the label's dark
            # grey); as a flat cell it drew a black patch on the lip
            tint = tuple(_srgb(v) for v in label_tint(mat.eff))
            if not any(mat.eff.get(h, (None,))[0] in (0, 1) for h in (LABEL_TINT, LABEL_BASE_TINT, modelbin.PARAM_COLOUR)):
                # a label with no tint of its own is a coloured picture, not lettering: the hybrid hypercar's centre-lock
                # crest (label_metallic_ch1, por_badge_021's base colour) drew in label_tint's white default, a plain white
                # shield
                tint = None
            badge = atlas.image(("wheel label", mat.name),
                                lambda mat=mat, tint=tint: emblem_picture(tex, mat, psize, tint=tint))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "embossed":
            # registry wheel_embossed_badges: a symbol embossed on the wheel (a wheel-paint material with only an alpha
            # mask and a normal map: a crest on a centre-lock nut), its colour lit by the normal map, cut out by the mask;
            # as a flat quad it drew a square on the nut
            badge = atlas.image(("wheel embossed", mat.name),
                                lambda mat=mat: knockoff_picture(tex, mat, psize,
                                                                 mask=tex.get(mat.eff[PARAM_ALPHA_TEXTURE][1])))
            got = ("wheel_emblem", (255, 255, 255, 255))
        elif kind == "rivet":
            # the rivet's colour lit by its normal map (as a knockoff's relief, sunken:
            # recesses on the real wheel, the map's dome read as a stud), cut out by its
            # round alpha. A `lug` is a nut, standing out as its map has it (a forged bronze
            # wheel's five: screw_024, a round nut with a six-lobed socket, one flat card
            # each at the bottom of its bore; on `inner_rim` they drew as five dark squares)
            badge = atlas.image(("wheel rivet", mat.name),
                                lambda mat=mat: knockoff_picture(tex, mat, psize, mask=rivet_parts(tex, mat)[1],
                                                                 sunken=mat.name.lower() != "lug"))
            got = ("wheel_emblem", (255, 255, 255, 255))
        if lv and weave_of(mat):
            # registry wheel_carbon_weave: on `rim` over the woven picture (weave_uvs below)
            badge = atlas.image(("wheel carbon weave",), weave_picture)
            got = ("rim", weave_swatch)
        # (`black` is the tyre-placement ring by name whatever its family: the NSX's rubber, the 2023 Lotus Emira's
        # blackhole, x 0.005-0.010 at the lip's radius)
        if mat.family == "blackhole" and mat.name.lower() not in WHEEL_BARREL + ("black",):
            # FM2023's pure-black filler (a wire wheel's `hub`: a tube along the whole barrel at the rim's outer radius,
            # from the face): FM2023's tyre hides its front edge, FM4's tyre does not - a black band between the lip
            # and the tyre; through the spokes FM2023 shows the silver hub, not black
            counts["left out (blackhole filler)"] += 1
            continue
        if got is not None and got[0] in polished and mat.family in polished_families:
            got = (got[0], polished[got[0]])
        if got is None:
            continue
        for levels, sc, key in (({0} & lv, s0, ("fm23", mi, 0)), (lv - {0}, s, ("fm23", mi))):
            if not levels:
                continue
            m4, sw4 = got
            if lip_is_barrel and m4 == "outer_rim" and 0 not in levels:
                # LOD1-5: the barrel `inner_rim`, as FM4's own wire wheels have it there (x 0.048..0.093 at the lip's
                # radius, no outer_rim); head floats 1 / 3 read its x span (else LOD1 `rim`'s: the lip, 1 cm)
                m4, sw4 = "inner_rim", polished.get("inner_rim", sw4)
            tris = []
            uvs = ((weave_uvs(md.triangles(m)) if weave_of(mat) else md.triangle_uvs(m, 0)) if badge else None)
            xm = ring_x if ring_from is not None and mat.name.lower() == "black" else xmap
            if mi in nut_meshes and nut_back:
                xm = lambda x, nb=nut_back: xmap(x + nb)
            mesh_tris = md.triangles(m)
            weave_from = None
            if badge and weave_of(mat) and weave_cfg.get("tile_src"):
                if 0 in levels:
                    src_tris = list(md.triangles(m))
                    mesh_tris, uvs, froms = weave_split(src_tris)
                    if froms:
                        weave_from = (src_tris, froms)
                else:
                    # LOD1-5 (seen from afar, where the fine weave mips to its mean anyway): the weave's mean swatch, uncut
                    uvs = None
            if badge and src.wheel_emblem_uv and mat.name.lower() == src.wheel_emblem_uv["material"].lower():
                mesh_tris, uvs = emblem_uv_remap(list(md.triangles(m)), list(uvs), src.wheel_emblem_uv, report)
            elif badge and src.wheel_crest and mat.name.lower() == src.wheel_crest["material"].lower() and \
                    src.wheel_crest.get("size") is not None:
                # (a wheel_crest without "size" keeps the crest's own quad and UVs, as the source maps its picture)
                mesh_tris, uvs = crest_quad(list(md.triangles(m)), list(uvs), float(src.wheel_crest["size"]), report)
            elif badge and kind == "ring" and float(ring.get("turn_deg", 0.0)):
                # the ring turned about the wheel's axis (x), its lettering with it
                ca, sa = math.cos(math.radians(float(ring["turn_deg"]))), math.sin(math.radians(float(ring["turn_deg"])))
                mesh_tris = [tuple((x, y * ca - z * sa, y * sa + z * ca) for x, y, z in tri) for tri in md.triangles(m)]
            # registry wheel_zones: bands of one material by radius in another finish (zone_of)
            zones = [z for z in src.wheel_zones if z["material"].lower() == mat.name.lower()
                     and (z.get("levels") is None or levels & {int(c) for c in z["levels"]})]
            zoned = OrderedDict()
            for tri in mesh_tris:
                p = [(xm(x), y * sc, -z * sc) for x, y, z in tri]
                t = Tri((p[0], p[2], p[1]), mat)
                qb = None
                if uvs is not None:
                    q = next(uvs)
                    qb = tuple(badge(*q[i]) for i in range(3))
                    t.uv = (qb[0], qb[2], qb[1])
                elif disc:
                    t.uv = tuple(blur_disc_uv(tri[i][1], tri[i][2], disc_radius) for i in (0, 2, 1))
                zm4, zsw4 = m4, sw4
                if zones:
                    rs = [math.hypot(c[1], c[2]) for c in tri]
                    r = (min(rs) + max(rs)) / 2
                    zone = next((z for z in zones if z["r"][0] <= r < z["r"][1]), None)
                    if zone is not None:
                        zm4, zsw4 = zone["fm4"], zone_swatch(zone["rgb"])
                if 0 in levels and mat.family != "blur":
                    if weave_of(mat):
                        weave_faces.add(len(faces))
                    faces.append((tri, zm4, zsw4, qb))
                if zones:
                    zoned.setdefault((zm4, zsw4), []).append(t)
                tris.append(t)
            if zones:
                for zi, ((zm4, zsw4), ztris) in enumerate(zoned.items()):
                    smooth_normals_subset(ztris, ztris)
                    pieces.put("wheel", zm4, zsw4, key + ("zone", zi), levels, ztris)
                    counts[zm4] += len(ztris)
                report["wheel zones"] = (report.get("wheel zones", "") + f"{mat.name} LOD{min(levels)}: " + ", ".join(
                    f"{zm4} {zsw4[:3]} {len(zt)}" for (zm4, zsw4), zt in zoned.items()) + "; ")
                continue
            if weave_from is not None:
                weave_normals(tris, weave_from[0], weave_from[1], xm, sc, mat)
            else:
                smooth_normals_subset(tris, tris)
            pieces.put("wheel", m4, sw4, key, levels, tris)
            counts[m4] += len(tris)
    if step_lips:
        # the outer step's blur_lip, each triangle in the swatch of the face it stands for (ring_swatches; the lip's own
        # where no flat face votes), normals smoothed per swatch as the other meshes per mesh
        outer = max(lip_radii)
        rings = ring_swatches(faces, outer, voting=frozenset(weave_faces))
        took = Counter()
        for mi, m, mat, lv in step_lips:
            for levels, sc, key in (({0} & lv, s0, ("fm23", mi, 0)), (lv - {0}, s, ("fm23", mi))):
                if not levels:
                    continue
                groups = OrderedDict()
                for tri in md.triangles(m):
                    # the middle of the triangle's radial span: both triangles of a ring quad vote alike (by centroid they
                    # alternated where a ring's swatch changes inside the quad: a sawtooth round the 2017 A110's lip)
                    rs = [math.hypot(p[1], p[2]) for p in tri]
                    r = (min(rs) + max(rs)) / 2
                    sw = rings[min(BLUR_STEP_RINGS - 1, int(r / outer * BLUR_STEP_RINGS))] or blur_lip_swatch
                    p = [(xmap(x), y * sc, -z * sc) for x, y, z in tri]
                    groups.setdefault(tuple(sw), []).append(Tri((p[0], p[2], p[1]), mat))
                for sw, tris in groups.items():
                    smooth_normals_subset(tris, tris)
                    pieces.put("wheel", "blur_lip", sw, key + (sw,), levels, tris)
                    counts["blur_lip"] += len(tris)
                    took[sw] += len(tris)
        report["wheel blur step"] = (f"blurLip from r {step_from:.4f} (of the disc's {disc_radius:.4f}): pictures clear from "
                                     f"there, blurred spokes x {BLUR_SPOKE_GAIN}; blur_lip swatches " +
                                     ", ".join(f"{sw} {n}" for sw, n in took.items()))
    for fi, fill in enumerate(src.wheel_fills):
        # registry wheel_fills [{"r": [r0, r1], "x": depth (the source wheel's units: 0 its outer face, 1 the barrel's back),
        # "fm4": FM4 wheel material, "rgb": [r, g, b], "levels": "0", "why"}]: a flat ring facing out at that depth, behind
        # holes the source cover has and the car does not (a beauty ring drawn plain behind a cover's vent slots)
        r0, r1, x = float(fill["r"][0]), float(fill["r"][1]), float(fill["x"])
        lvs = {int(c) for c in fill.get("levels", "0")}
        n = 96
        for levels, sc, key in (({0} & lvs, s0, ("fill", fi, 0)), (lvs - {0}, s, ("fill", fi))):
            if not levels:
                continue
            tris = []
            for k in range(n):
                a0, a1 = 2 * math.pi * k / n, 2 * math.pi * (k + 1) / n
                q = [(x, r * math.cos(a), r * math.sin(a)) for r, a in ((r0, a0), (r1, a0), (r1, a1), (r0, a1))]
                for tri in ((q[0], q[1], q[2]), (q[0], q[2], q[3])):
                    p = [(xmap(px), py * sc, -pz * sc) for px, py, pz in tri]
                    t = Tri((p[0], p[2], p[1]), Mat("wheel_fill"))
                    if t.fn is not None and t.fn[0] > 0:            # facing out of the wheel (-x, as its face)
                        t = Tri((p[0], p[1], p[2]), Mat("wheel_fill"))
                    tris.append(t)
            smooth_normals_subset(tris, tris)
            pieces.put("wheel", fill["fm4"], zone_swatch(fill["rgb"]), key, levels, tris)
            counts[fill["fm4"]] += len(tris)
        report["wheel fills"] = (report.get("wheel fills", "") + f"r {r0}-{r1} at x {x} ({fill['fm4']}); ")
    if "black" not in {m.name.lower() for m in mats.values()}:
        # FM4's tyre-placement ring at the lip's edge (wheel_black_ring), LOD0 as FM4's own: head floats 0 / 4 / 6 read
        # its x span (else outer_rim's, the whole barrel: the 2015 Cayman GTS's wheel has neither ring nor `black`)
        lip_pts = [p for m in md.meshes if "0" in m["levels"]
                   and (mats.get(m["material"]) or Mat("?")).name.lower() == "lip"
                   for tri in md.triangles(m) for p in tri]
        lip_r = max((math.hypot(p[1], p[2]) for p in lip_pts), default=FM23_WHEEL_RADIUS)
        # A lip whose full radius lies on its front face (the A110's flat-faced lip: 0.1406
        # at x 0; rounded lips, as the Cayman GTS's, reach theirs 2.4-3.9 mm behind it)
        # meets the ring there, the two fighting in a dashed line round the rim: that ring
        # goes WHEEL_BLACK_INSET inside, under the lip. The others keep theirs as built.
        face_r = max((math.hypot(p[1], p[2]) for p in lip_pts if abs(p[0]) < 0.001), default=0.0)
        ring_r = lip_r - WHEEL_BLACK_INSET if face_r > lip_r - 0.0001 else lip_r
        # A wheel whose outer ring reaches in front of the face plane x 0 (the hybrid hypercar's silver ring, `rim`, to x -0.0031,
        # no `lip` or `black` material): FM4 starts its tyre at this ring, so a ring at x 0 left the wheel's edge standing
        # out of the tyre.  The ring starts at that
        # front instead, as the 2023 Lotus Emira's set-back ring at its lip's (report `wheel tyre ring`)
        edge_xs = [p[0] for m in md.meshes if "0" in m["levels"]
                   and (mats.get(m["material"]) or Mat("?")).name.lower() not in WHEEL_BARREL
                   and (mats.get(m["material"]) or Mat("?")).family not in ("blur", "blackhole")
                   for tri in md.triangles(m) for p in tri if math.hypot(p[1], p[2]) > ring_r - WHEEL_EDGE_BAND]
        ring_front = (min(edge_xs) if src.wheel_edge_ring and edge_xs and min(edge_xs) < -WHEEL_FRONT_TOLERANCE
                      else 0.0)
        if ring_front:
            report["wheel tyre ring"] = (f"generated at the wheel edge's front, FM2023 x {ring_front:.4f} (in front of the "
                                         f"face plane), FM4 x {xmap(ring_front):.4f}")
        tris = []
        for tri in wheel_black_ring(WHEEL_BLACK_DEPTH * face_depth / mount_depth, ring_r):
            p = [(xmap(x + ring_front), y * s0, -z * s0) for x, y, z in tri]
            tris.append(Tri((p[0], p[2], p[1]), Mat("wheel_black")))
        smooth_normals_subset(tris, tris)
        pieces.put("wheel", "wheel_black", WHEEL_BLACK, ("ring",), [0], tris)
        counts["wheel_black (tyre-placement ring)"] += len(tris)
    # the donor's low-detail tyre (FM4 draws its own tyre on the rim at LOD0, the wheel file's at LOD1-5)
    tp = tmpl.model.parts[0]
    for si, sub in enumerate(tp.subs):
        if sub.material.lower() == "tire" and sub.lod > 0:
            tris = carbin_tris(tp, sub, Mat("tire"))
            smooth_normals_subset(tris, tris)
            pieces.put("wheel", "tire", (28, 28, 28, 255), ("donor", si), [sub.lod], tris)
            counts["tire (the donor's)"] += len(tris)
    rep = Counter()
    subs = pieces.subsections({0, 1, 2, 3, 4, 5})["wheel"]
    # the swatch cells in the order the wheel had them before its blur subsections (which sort first): blur_lip's swatch
    # is the lip's own, so the wheel's sheets stay as they were
    for _, m4, sw4, tris in subs:
        if m4 not in ("blur_lip", "blur_rim") and tris[0].uv is None:
            atlas.uv(sw4)
    part = make_part("wheel", subs, "split", rep, atlas, index32=True, damage=False)
    template_morph(part)
    c = model3car.make_model(tmpl, [part], [0, 1, 2, 3, 4, 5])
    c.kind = carbin.KIND_WHEEL
    c.head = tmpl.head
    floats = fm3conv.wheel_head_floats(carbin.Carbin.parse(c.to_bytes()))
    c.head = tmpl.head[:0x18] + struct.pack(">12f", *floats) + tmpl.head[0x18 + 48:]
    data = c.to_bytes()
    probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4)
    if probs:
        raise ConvError(f"wheel model fails FM4's checks: {probs[:3]}")
    mount_from = "registry wheel_rear" if mount_override is not None else "FM2023's rotor hat"
    report["wheel"] = (f"FM2023 {found[0][0]}: FM4 template rim (LOD0 x {s0:.3f}, lip {LIP_14} -> {LIP_24} m at "
                       f"14 -> 24 in; LOD1-5 x {s:.3f}), face depth {face_depth:.3f} -> {mount_depth:.4f} "
                       f"({mount_from}, mounting plane x {x0 + mount_depth:.4f}), width {width:.3f}; "
                       + ", ".join(f"{k} {v}" for k, v in counts.items())
                       + "; head floats " + " ".join(f"{v:.4f}" for v in floats)
                       + " (the donor's " + " ".join(f"{v:.4f}" for v in head) + ")")
    return {"data": data, "faces": faces, "disc_radius": disc_radius, "step_from": step_from, "floats": floats,
            "blur_lip_swatch": blur_lip_swatch}


# ----------------------------------------------------------------------------------------------
# The brakes

PARAM_RMAO_TEXTURE = 0x8D9C56EF       # roughness / metalness / AO texture (..._rmao_...swatchbin) [I]
HOLE = (24, 24, 26)                   # a drilled hole in the rotor picture (FM4's R8 paints them dark too)


def rotor_picture(lib, eff, size=PICTURE):
    """RGBA bytes (`size` square) of a rotor face for FM4, or None: FM2023's rotor face is one picture of
    the whole disc (UV 0..1 over a flat disc), flat grey with the drilled holes cut in its alpha; the
    carbon-ceramic grain lives in its roughness map (red), which FM4's rotor material cannot read.  So the
    grain is shaded into the colour (rough matrix lighter, glossy fibres darker), the holes painted dark and
    the AO (blue) applied, as FM4's own rotor pictures are painted (the R8's: drilled disc with dark holes)."""
    base = eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
    rmao = eff.get(PARAM_RMAO_TEXTURE, (None, None))[1]
    col = lib.texture(base, size) if base else None
    if col is None:
        return None
    rough = lib.texture(rmao, size) if rmao else None
    rs = [rough[i] for i in range(0, len(rough), 4)] if rough else None
    mean = sum(rs) / len(rs) if rs else 0
    out = bytearray(size * size * 4)
    for i in range(size * size):
        o = i * 4
        a = col[o + 3]
        k = 1.0
        if rough:
            k = (1.0 + 1.3 * (rough[o] - mean) / 255.0) * (0.55 + 0.45 * rough[o + 2] / 255.0)
        rgb = [min(255, max(0, round(col[o + c] * k))) for c in range(3)]
        t = a / 255.0                              # hole edges blend into the hole colour
        out[o:o + 4] = bytes([round(rgb[c] * t + HOLE[c] * (1 - t)) for c in range(3)] + [255])
    return bytes(out)


PARAM_ALPHA_TEXTURE = 0x698CA64F      # a badge's alpha mask (..._alpha_...swatchbin; red) [I]


def _hull(pts):
    """The convex hull of 2D points, counter-clockwise (u right, v down as the texture is stored)."""
    pts = sorted(set(pts))
    if len(pts) < 3:
        return pts

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lo, hi = [], []
    for p in pts:
        while len(lo) >= 2 and cross(lo[-2], lo[-1], p) <= 0:
            lo.pop()
        lo.append(p)
    for p in reversed(pts):
        while len(hi) >= 2 and cross(hi[-2], hi[-1], p) <= 0:
            hi.pop()
        hi.append(p)
    return lo[:-1] + hi[:-1]


def _clip_convex(poly, clip):
    """poly cut to the convex counter-clockwise polygon clip (Sutherland-Hodgman)."""
    for a, b in zip(clip, clip[1:] + clip[:1]):
        def side(p):
            return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])
        out = []
        for p, q in zip(poly, poly[1:] + poly[:1]):
            sp, sq = side(p), side(q)
            if sp >= 0:
                out.append(p)
            if (sp >= 0) != (sq >= 0):
                t = sp / (sp - sq)
                out.append((p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1])))
        poly = out
        if not poly:
            break
    return poly


BADGE_FIT_MARGIN = 2.0      # texels kept clear between a fitted badge's ink and its window's edge


def fit_badge_ink(w, h, rgb, alpha, window):
    """(rgb, alpha, scale) with the ink moved and scaled down into the part of the badge quad's UV window (its
    texture coordinates) that both sides show: the right side's quad is the left's mirrored with V flipped
    across the window (build_brakes), so a slanted window (a parallelogram, the logo drawn undistorted through
    it) crops the mirrored side at the other corners.  FM2023's own front logo is cut by its window; the
    mirrored side lost the first letter.  scale None: the ink already fits."""
    vs = [v for _, v in window]
    cv = min(vs) + max(vs)
    p = _hull([(u * w, v * h) for u, v in window])
    q = _hull([(u * w, (cv - v) * h) for u, v in window])
    area = _clip_convex(p, q)
    if len(area) < 3:
        return rgb, alpha, None
    # the ink's outline: each row's first and last inked texel, their corners
    pts = []
    for r in range(h):
        xs = [x for x in range(w) if alpha[r * w + x] > 32]
        if xs:
            pts += [(xs[0], r), (xs[0], r + 1), (xs[-1] + 1, r), (xs[-1] + 1, r + 1)]
    if not pts:
        return rgb, alpha, None
    ink = _hull(pts)
    edges = []
    for a, b in zip(area, area[1:] + area[:1]):
        ex, ey = b[0] - a[0], b[1] - a[1]
        ln = math.hypot(ex, ey)
        if ln > 1e-9:
            # inside, BADGE_FIT_MARGIN clear: f(p) = (e x (p - a)) / |e| >= margin
            edges.append((a, ex / ln, ey / ln))

    def f(e, p):
        a, ex, ey = e
        return ex * (p[1] - a[1]) - ey * (p[0] - a[0])
    if all(f(e, p) >= BADGE_FIT_MARGIN for e in edges for p in ink):
        return rgb, alpha, None
    # centred in the shared area (its centroid) and scaled about the ink's own centre until every edge clears
    a2 = cx = cy = 0.0
    for (x0, y0), (x1, y1) in zip(area, area[1:] + area[:1]):
        cr = x0 * y1 - x1 * y0
        a2 += cr
        cx += (x0 + x1) * cr
        cy += (y0 + y1) * cr
    c = (cx / (3 * a2), cy / (3 * a2))
    ic = ((min(x for x, _ in ink) + max(x for x, _ in ink)) / 2, (min(y for _, y in ink) + max(y for _, y in ink)) / 2)
    k = 1.0
    for e in edges:
        room = f(e, c) - BADGE_FIT_MARGIN
        for p in ink:
            # f(c + k (p - ic)) = f(c) + k g, g the linear part
            g = f(e, (c[0] + p[0] - ic[0], c[1] + p[1] - ic[1])) - f(e, c)
            if g < 0:
                k = min(k, room / -g)
    k = max(k, 0.05)
    out_rgb, out_a = bytearray(w * h * 4), [0] * (w * h)
    for y in range(h):
        for x in range(w):
            # the source of this texel's centre, bilinear between texel centres (colour weighted by its alpha)
            sx = ic[0] + (x + 0.5 - c[0]) / k - 0.5
            sy = ic[1] + (y + 0.5 - c[1]) / k - 0.5
            x0, y0 = math.floor(sx), math.floor(sy)
            fx, fy = sx - x0, sy - y0
            acc_a, acc = 0.0, [0.0, 0.0, 0.0]
            for dy, wy in ((0, 1 - fy), (1, fy)):
                for dx, wx in ((0, 1 - fx), (1, fx)):
                    xx, yy = x0 + dx, y0 + dy
                    if 0 <= xx < w and 0 <= yy < h and wx * wy > 0:
                        i = yy * w + xx
                        wa = wx * wy * alpha[i]
                        acc_a += wa
                        for ch in range(3):
                            acc[ch] += wa * rgb[i * 4 + ch]
            o = (y * w + x) * 4
            out_a[y * w + x] = round(acc_a)
            if acc_a > 0:
                out_rgb[o:o + 3] = bytes(min(255, round(v / acc_a)) for v in acc)
            out_rgb[o + 3] = 255
    return bytes(out_rgb), out_a, k


def badge_texture(lib, path, size, box=None, width=None, car_tex=None):
    """(w, h, RGBA bytes, level width) of a calliper badge's texture for badge_picture, or None.  Unboxed: the level
    `size` wide when it is at most `size` high (the frozen cars' pictures), else the widest level no side of
    which passes `size` (a tall picture: the V12 hypercar's maker emblem, 512 x 1024 along the calliper; refused, it
    drew as a plain strip).  box (u0, u1, v0, v1): only that part
    of the texture (a shared symbol sheet: the front-engine GT's calliper shield, 0.55 x 0.12 of
    its own <car>_symbols_embossed), from the level at which it is at most `size` across.  width: that level
    (the mask read at its picture's).  car_tex: a TexCache for the car's own textures, read when the library lacks one."""
    if box is None and width is None:
        got = lib.texture(path, size, square=False)
        if got is not None and got[1] <= size:
            return got + (size,)
    tries = [width] if width else [1 << k for k in range(13, 1, -1)]
    for tw in tries:
        got = lib.texture(path, tw, square=False)
        if got is None and car_tex is not None:
            # the car's own texture (in its zip, not the shared library: the front-engine GT's symbol sheet), box-filtered
            # down to the level
            full = car_tex.get(path)
            if full is not None and full[0] >= tw and full[0] % tw == 0:
                f = full[0] // tw
                fw, fh, fpx = full
                th = fh // f
                out = bytearray(tw * th * 4)
                for y in range(th):
                    for x in range(tw):
                        acc = [0, 0, 0, 0]
                        for dy in range(f):
                            o = ((y * f + dy) * fw + x * f) * 4
                            for dx in range(f):
                                for k in range(4):
                                    acc[k] += fpx[o + dx * 4 + k]
                        out[(y * tw + x) * 4:(y * tw + x) * 4 + 4] = bytes(round(v / (f * f)) for v in acc)
                got = (tw, th, bytes(out))
        if got is None:
            continue
        w, h, px = got
        x0, x1 = (int(box[0] * w), min(w, math.ceil(box[1] * w))) if box else (0, w)
        y0, y1 = (int(box[2] * h), min(h, math.ceil(box[3] * h))) if box else (0, h)
        if width is None and (x1 - x0 > size or y1 - y0 > size):
            continue
        if (x0, x1, y0, y1) != (0, w, 0, h):
            px = b"".join(px[(y * w + x0) * 4:(y * w + x1) * 4] for y in range(y0, y1))
        return x1 - x0, y1 - y0, px, tw
    return None


def badge_picture(lib, eff, bg, u_end=None, size=PICTURE, ink=None, window=None, fit=None, box=None, tint=None,
                  car_tex=None, legacy=False):
    """(w, h, RGBA bytes) of a badge decal for FM4 (`size` texels wide), or None: FM2023's badge is cut out of
    its quad by an alpha mask (the calliper's "NSX-R", 512 x 128), which FM4's calliper material cannot do;
    so the letters are painted over the part's own colour `bg` (sRGB), as FM4 paints its decals into the
    sheet (the flat badge quad drew as a white slab on the black calliper).
    ink (sRGB): the letters' colour when the base is a flat texture and the shape is only in the mask (a carbon-ceramic
    calliper's maker lettering, flat_texture_white tinted black over a 512 x 128 alpha): without
    it the picture was never made and the quad drew flat in the tint, no logo.
    box: the part of the texture the badge uses (badge_texture); tint (sRGB): a label's own colour, the picture's
    only for its shape (label_tint: the V12 hypercar's maker emblem, black in its picture, orange by LABEL_BASE_TINT).
    legacy: as the frozen cars were built (registry brake_badge_fixes false): the library's level `size` wide only,
    and every short central mark cleared."""
    base = eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
    mask = eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1]
    if legacy:
        got = lib.texture(base, size, square=False) if base else None
        got = got + (size,) if got else None
    else:
        # a flat base is no picture: the shape is in the mask, in `ink` (below)
        got = badge_texture(lib, base, size, box, car_tex=car_tex) if base and "flat_texture" not in base.lower() else None
    col, level = (got[:3], got[3]) if got else (None, size)
    if col is None and ink is not None and mask and "flat_texture" in (base or "flat_texture").lower():
        if BRAKE_INK_BOX and box is not None and not legacy:
            # registry brake_ink_box: the ink's shape from the same part of the mask the alpha reads (a mask holding two
            # names and an arrow, each calliper using one: the whole mask's size against the boxed alpha's left no alpha,
            # and the badge drew as a solid tint rectangle)
            shape = badge_texture(lib, mask, size, box, car_tex=car_tex)
            if shape is not None:
                level = shape[3]
        else:
            shape = lib.texture(mask, size, square=False)
        if shape is not None:
            col = (shape[0], shape[1], bytes(tuple(ink[:3]) + (255,)) * (shape[0] * shape[1]))
    if col is None or col[1] > size:
        return None
    w, h, rgb = col
    if tint is not None and got is not None:
        rgb = bytes(v for i in range(0, len(rgb), 4) for v in (*tint[:3], rgb[i + 3]))
    if mask and (box is not None or level != size):
        al = badge_texture(lib, mask, size, box, width=level, car_tex=car_tex)
        al = al[:3] if al else None
    else:
        al = lib.texture(mask, size, square=False) if mask else None
    if al is not None and al[:2] != (w, h):
        al = None
    alpha = [(al[2][i * 4] if al else rgb[i * 4 + 3]) for i in range(w * h)]
    # Trailing punctuation: from the end of the part's visible range (u_end) back to the last
    # full-height letter, columns whose ink is much shorter than the letters are cleared ("NSX-R": the
    # calliper's quad ends just past the "-", which showed as a sliver after "NSX"; the real car's
    # callipers read "NSX"). The letters join through their anti-aliasing, so this works per column.
    if u_end is not None:
        # beyond the part's visible range: nothing
        for x in range(min(w, int(u_end * w) + 3), w):
            for r in range(h):
                alpha[r * w + x] = 0
        # islands of solid ink (alpha > 128, 8-connected): one much shorter than the letters, within the
        # middle of their band, is punctuation and is cleared with its anti-aliased edge (2 texels around,
        # inside the band only, so a neighbouring letter's foot is kept)
        # Not a dot over a letter: the i-dots of a script maker's name are as short and as central, and were
        # cleared with the rest
        solid = [alpha[i] > 128 for i in range(w * h)]
        rows = [i // w for i in range(w * h) if solid[i]]
        if rows:
            top, bottom = min(rows), max(rows)
            band = bottom - top + 1
            seen = [False] * (w * h)
            comps = []
            for i0 in range(w * h):
                if not solid[i0] or seen[i0]:
                    continue
                stack, comp = [i0], []
                seen[i0] = True
                while stack:
                    i = stack.pop()
                    comp.append(i)
                    r, x = divmod(i, w)
                    for dr in (-1, 0, 1):
                        for dx in (-1, 0, 1):
                            rr, xx = r + dr, x + dx
                            if 0 <= rr < h and 0 <= xx < w and solid[rr * w + xx] and not seen[rr * w + xx]:
                                seen[rr * w + xx] = True
                                stack.append(rr * w + xx)
                rs = [i // w for i in comp]
                xs = [i % w for i in comp]
                short = (max(rs) - min(rs) + 1 < 0.4 * band and min(rs) > top + 0.2 * band
                         and max(rs) < bottom - 0.2 * band)
                comps.append((short, min(rs), max(rs), min(xs), max(xs)))
            # only marks after the last full-height letter: a short letter inside the name stays (brembo's "r", a stub at
            # the x-height, cleared it read "b.embo")
            # (a letter cut by the visible range's end is not one: the NSX's "R" past its quad's end, cleared above but
            # for the margin's sliver, left the "-" before it kept)
            # (centres compared: the NSX's "X" reaches 2 texels past the start of its "-")
            edge = min(w, int(u_end * w) + 3) - 2
            last = -1 if legacy else max(((o[3] + o[4]) / 2 for o in comps if not o[0] and o[4] < edge), default=-1)
            for short, r0, r1, x0, x1 in comps:
                # a dot over a letter (another island below it, overlapping it across) is kept
                if short and (x0 + x1) / 2 > last and not any(o[1] > r1 and o[3] <= x1 and o[4] >= x0 for o in comps):
                    for r in range(max(0, r0 - 2), min(h, r1 + 3)):
                        for x in range(max(0, x0 - 2), min(w, x1 + 3)):
                            alpha[r * w + x] = 0
    if window:
        # registry brake_badge_fit: the ink inside the window both sides show (fit_badge_ink); fit: a dict for its scale
        rgb, alpha, k = fit_badge_ink(w, h, rgb, alpha, window)
        if fit is not None:
            fit["scale"] = k
    out = bytearray(bytes(bg[:3]) + b"\xff") * (w * h)
    for i in range(w * h):
        o = i * 4
        a = alpha[i] / 255.0
        out[o:o + 3] = bytes(round(rgb[o + c] * a + bg[c] * (1 - a)) for c in range(3))
    return w, h, bytes(out)


def brake_material(mat, kind):
    """(FM4 brake material, swatch RGBA): FM4's calliper files use `caliper`, rotors `rotor` and `hub`."""
    rgba = (tuple(mat.colour) + (255,)) if mat.colour else (120, 120, 124, 255)
    if kind == "caliper":
        return "caliper", rgba
    if "rotor" in mat.name.lower() or mat.family == "rotor":
        return "rotor", rgba
    return "hub", rgba


def badge_ground(md, mats, badge, lod0, kind, skip=frozenset()):
    """The colour a brake badge sits on: the brake colour of the surface nearest the badge's centre.  Not the part's
    largest mesh: a rear calliper's black inner body can outnumber its red paint (561 to 530 triangles), and the
    lettering drawn on black showed as a black box on the red calliper.  skip: material names
    (lower case) never taken as the ground (registry brake_ground_skip)."""
    pts = [tuple(v[:3]) for tri in md.triangles(badge) for v in tri]
    c = tuple(sum(p[k] for p in pts) / len(pts) for k in range(3))
    best = None
    for m in lod0:
        mat = mats.get(m["material"]) or Mat("?")
        if m is badge or "\\badge\\" in mat.base.lower() or mat.name.lower() in skip:
            continue
        for tri in md.triangles(m):
            q = closest_on_triangle(c, *(tuple(v[:3]) for v in tri))
            d = sum((q[k] - c[k]) ** 2 for k in range(3))
            if best is None or d < best[0]:
                best = (d, mat)
    return brake_material(best[1], kind)[1] if best else None


def disc_resize(src, lib, models, cdata, corner, tw, side, x0, shift, report):
    """Registry "brake_discs": {"front_mm", "rear_mm": a disc diameter, "face": "drilled"} - the source's brakes at another
    disc size (an option the source car does not have fitted: a car modelled on its steel discs given the maker's bigger
    ceramic ones).  For one left corner, in build_brakes' frame (the wheel's axis along x): {"rotor": point map, "caliper":
    point map, "face": bool, "r_in", "r_old", "r_new", ...}.  The disc's friction ring is stretched outward from its inner
    edge to the new radius (the hat and the ring's inner edge stay), its thickness kept; the calliper moves out along its
    own radial direction by the radius gained, as the bigger disc's calliper sits."""
    cfg = src.brake_discs
    want = cfg.get("front_mm" if corner[1] == "F" else "rear_mm")
    pts = {}
    for kind in ("caliper", "rotor"):
        base, rows = cdata[kind]
        md = modelbin.Model(models[base])
        mats = {mid: lib.resolve(n, md.material_data[mid]) for mid, n in md.materials.items()}
        R = [rows[0][:3], rows[1][:3], rows[2][:3]]
        T = rows[3][:3]
        allp, face = [], []
        for m in md.meshes:
            if "0" not in m["levels"]:
                continue
            fam = (mats.get(m["material"]) or Mat("?")).family
            for tri in md.triangles(m):
                for v in tri:
                    car = [v[0] * R[0][k] + v[1] * R[1][k] + v[2] * R[2][k] + T[k] for k in range(3)]
                    d = [car[k] - tw[k] for k in range(3)]
                    q = (d[0] - side * x0, d[1] - shift[0], -(d[2] - shift[1]))
                    allp.append(q)
                    if fam == "rotor":
                        face.append(q)
        pts[kind] = (allp, face)
    r_old = max(math.hypot(q[1], q[2]) for q in pts["rotor"][0])
    if not want:
        return None
    r_new = want / 2000.0
    # the friction ring's inner edge: the disc face's smallest radius (its points past 40 % of the disc: a face mesh can
    # reach in to the hat, one of FM7's rear discs to its centre)
    ring = [math.hypot(q[1], q[2]) for q in pts["rotor"][1]]
    ring = [r for r in ring if r >= 0.4 * r_old]
    r_in = min(ring) if ring else 0.6 * r_old
    k = (r_new - r_in) / (r_old - r_in)
    cy = sum(q[1] for q in pts["caliper"][0]) / len(pts["caliper"][0])
    cz = sum(q[2] for q in pts["caliper"][0]) / len(pts["caliper"][0])
    cl = math.hypot(cy, cz)
    dy, dz = cy / cl * (r_new - r_old), cz / cl * (r_new - r_old)

    def rotor(q):
        r = math.hypot(q[1], q[2])
        if r <= r_in or r < 1e-9:
            return q
        f = (r_in + (r - r_in) * k) / r
        return (q[0], q[1] * f, q[2] * f)

    def caliper(q):
        return (q[0], q[1] + dy, q[2] + dz)
    reach = max(math.hypot(q[1] + dy, q[2] + dz) for q in pts["caliper"][0])
    report.setdefault("brake discs", []).append(
        f"{corner} disc {r_old * 2000:.0f} -> {r_new * 2000:.0f} mm (ring {r_in * 1000:.1f}-{r_old * 1000:.1f} -> "
        f"{r_in * 1000:.1f}-{r_new * 1000:.1f} mm radius), calliper {(r_new - r_old) * 1000:+.1f} mm out, reaching "
        f"{reach * 1000:.1f} mm from the axis (x {min(q[0] for q in pts['caliper'][0]):+.3f}.."
        f"{max(q[0] for q in pts['caliper'][0]):+.3f})")
    return {"rotor": rotor, "caliper": caliper, "face": cfg.get("face") == "drilled", "r_in": round(r_in, 5),
            "r_old": r_old, "r_new": r_new, "reach": reach}


DISC_CERAMIC = (92, 92, 96)        # a ceramic disc's grey (FM7's own rotor tint, 0.1 linear = 89, a little cooler) [I]
DISC_MOTTLE = 4                    # +- levels of the ceramic's grain, a texel at a time


DISC_TURNS = 17 / 16                # turns of the disc a drilled-face strip covers (the face's triangles span the seam)
DISC_STRIPS = ((1024, 48), (512, 24), (256, 12))   # strip sizes tried in turn (texels round the disc, across the ring)


DISC_HOLE_MM = 3.0                 # a drilled hole's radius (FM7's pattern dots are ~2.5 mm across: a texel or less) [I]


def hole_centres(pat):
    """[(u, v)] in 0..1 of the dark dots of a drilled-hole pattern picture (w, h, RGBA; dark red = a hole), wrapped."""
    pw, ph, px = pat
    dark = [px[(y * pw + x) * 4] < 128 for y in range(ph) for x in range(pw)]
    seen, out = [False] * (pw * ph), []
    for i0 in range(pw * ph):
        if not dark[i0] or seen[i0]:
            continue
        stack, comp = [i0], []
        seen[i0] = True
        while stack:
            i = stack.pop()
            comp.append(i)
            y, x = divmod(i, pw)
            for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                j = ((y + dy) % ph) * pw + (x + dx) % pw
                if dark[j] and not seen[j]:
                    seen[j] = True
                    stack.append(j)
        # the dot's centre, unwrapped about its first texel
        y0, x0 = divmod(comp[0], pw)
        xs = [((i % pw) - x0 + pw // 2) % pw - pw // 2 + x0 for i in comp]
        ys = [((i // pw) - y0 + ph // 2) % ph - ph // 2 + y0 for i in comp]
        out.append(((sum(xs) / len(xs) + 0.5) / pw % 1.0, (sum(ys) / len(ys) + 0.5) / ph % 1.0))
    return out


def disc_picture(lib, eff, w, h, ring):
    """RGBA bytes (w x h) of a drilled ceramic disc face as a polar strip: x round the disc (DISC_TURNS turns over the
    width), y across the friction ring from its outer edge; ceramic grey with a fine grain, the holes dark.  FM7 draws the
    holes procedurally (fm7src ROTOR_PATTERN repeated ROTOR_REPEATS over the disc's polar UVs, u round the disc and v across
    the ring from its outer edge, as here): its dots are placed so, each drawn DISC_HOLE_MM round on a ring of `ring` =
    (inner, outer radius, metres; the front disc's), 2 x 2 samples a texel."""
    import fm7src
    pat = lib.texture(eff[fm7src.ROTOR_PATTERN][1], 128, square=False) if fm7src.ROTOR_PATTERN in eff else None
    rep = eff.get(fm7src.ROTOR_REPEATS, (None, (18.0, 1.5)))[1]
    dots = hole_centres(pat) if pat is not None else []
    tile_u = 2 * math.pi * (ring[0] + ring[1]) / 2 / rep[0] * 1000      # a pattern tile, mm round the disc
    tile_v = (ring[1] - ring[0]) / rep[1] * 1000                          # and across the ring
    out = bytearray(w * h * 4)
    seed = 0x9E3779B1
    for j in range(h):
        for i in range(w):
            hole = 0.0
            for sj in (0.25, 0.75):
                for si in (0.25, 0.75):
                    fu = ((i + si) / w * DISC_TURNS * rep[0]) % 1.0
                    fv = ((j + sj) / h * rep[1]) % 1.0
                    for du, dv in dots:
                        ex = (fu - du + 0.5) % 1.0 - 0.5
                        ey = (fv - dv + 0.5) % 1.0 - 0.5
                        if (ex * tile_u) ** 2 + (ey * tile_v) ** 2 <= DISC_HOLE_MM ** 2:
                            hole += 0.25
                            break
            seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
            n = (seed >> 16) % (2 * DISC_MOTTLE + 1) - DISC_MOTTLE
            o = (j * w + i) * 4
            out[o:o + 4] = bytes(round((DISC_CERAMIC[c] + n) * (1 - hole) + HOLE[c] * hole) for c in range(3)) + b"\xff"
    return bytes(out)


def disc_uv(p, r_in, r_new):
    """A drilled-face triangle's (u, v) on disc_picture's strip from its three points (build_brakes' frame): u the angle
    in turns over DISC_TURNS, unwrapped across the seam, v from the ring's outer edge (0) to its inner (1)."""
    a = [(math.atan2(q[2], q[1]) / (2 * math.pi)) % 1.0 for q in p]
    a = [x - 1.0 if x - a[0] > 0.5 else x + 1.0 if x - a[0] < -0.5 else x for x in a]
    if min(a) < 0:
        a = [x + 1.0 for x in a]
    return tuple((x / DISC_TURNS, min(1.0, max(0.0, (r_new - math.hypot(q[1], q[2])) / (r_new - r_in))))
                 for x, q in zip(a, p))


def build_brakes(src, lib, atlas, templates, media, x0, report):
    """{file: bytes} of the four `_<caliper|rotor><corner>_lod0.carbin`: FM2023's own callipers and rotors at
    their LOD0, placed by the car data file's transforms in each corner's wheel frame and moved into FM4's
    (the wheel's outer face at x0, the tyre mid-plane at 0, outward -x on the left and +x on the right; z
    mirrored).  templates: the donor's brake models ({"caliperlf": bytes, ...}) for their file heads."""
    corners = src.corners()
    models = {}
    for rel, data in modelbin.entries(str(src.zip), ("*/brakes/*.modelbin",)):
        if "__slod" not in rel.lower():
            models[rel.lower().rsplit("/", 1)[-1][:-len(".modelbin")]] = data
    out, counts = OrderedDict(), Counter()
    car_tex = TexCache(lib, str(src.zip))     # the car's own badge textures (badge_texture)
    # The left corners are converted and the right ones mirrored from them, as FM4's own right brake files
    # mirror the left (the R8's callipers sit at x +-0.0035).  FM2023's right-front rotor is placed 2.5 cm
    # further outboard than the left's (6.8 cm inboard of the wheel face against 9.3, while both callipers
    # and both rear rotors match), which would push it into the hub face.
    left_tris = {}
    for corner in ("LF", "RF", "LR", "RR"):
        if corner[0] == "R":
            for kind in ("caliper", "rotor"):
                pieces = Pieces()
                for (fm4mat, sw, mi), (tris, srcs, remap) in left_tris[(kind, "L" + corner[1])].items():
                    mirrored = []
                    for t, src_uv in zip(tris, srcs):
                        g = Tri(tuple((-p[0], p[1], p[2]) for p in (t.p[0], t.p[2], t.p[1])), t.src)
                        g.n = [(-n[0], n[1], n[2]) for n in (t.n[0], t.n[2], t.n[1])]
                        if remap:
                            # lettering: flipped across the badge, so the mirrored decal reads the right way
                            g.uv = tuple(remap(*src_uv[i]) for i in (0, 2, 1))
                        elif t.uv:
                            g.uv = (t.uv[0], t.uv[2], t.uv[1])
                        mirrored.append(g)
                    pieces.put(f"{kind}{corner}", fm4mat, sw, mi, [0], mirrored)
                    counts[f"{kind}{corner}"] += len(mirrored)
                out[f"{media.lower()}_{kind}{corner.lower()}_lod0.carbin"] = brake_file(
                    pieces, f"{kind}{corner}", templates[f"{kind}{corner.lower()}"], atlas)
            continue
        cdata = corners.get(corner, {})
        if "wheel" not in cdata:
            raise ConvError(f"the car data file has no {corner} wheel transform")
        tw = cdata["wheel"][1][3][:3]
        side = -1.0 if tw[0] < 0 else 1.0
        inboard = src.brakes_inboard_rear if corner[1] == "R" else src.brakes_inboard
        if src.wheel_rear and corner == "LR":
            report["rear brakes inboard"] = (f"{inboard:.4f} m (registry wheel_rear; the front's {src.brakes_inboard:.4f})")
        # registry "brakes_on_axle": the corner's rotor and calliper moved together so the rotor's centre lies on the
        # wheel's axis. FM2023 spins each part about its own pivot; FM4 spins the brake models about the wheel's, so
        # a rotor placed off it swings round (the W16 hypercar's front rotors 8.7 mm under and 3.5 mm off their
        # wheels' centres, the rears 4.5 / 1.6 mm: "the brake discs wobble in motion"). The rotor models are centred
        # on their own pivots; unset, the parts stay where the data file puts them, as on the frozen cars
        shift = (0.0, 0.0)
        if src.brakes_on_axle and "rotor" in cdata:
            rt = cdata["rotor"][1][3][:3]
            shift = (rt[1] - tw[1], rt[2] - tw[2])
            report.setdefault("brakes on the axle", []).append(
                f"{corner} rotor and calliper moved {-shift[0] * 1000:+.1f} mm up, {-shift[1] * 1000:+.1f} mm along z")
        disc = disc_resize(src, lib, models, cdata, corner, tw, side, x0, shift, report) if src.brake_discs else None
        for kind in ("caliper", "rotor"):
            if kind not in cdata or cdata[kind][0] not in models:
                raise ConvError(f"no FM2023 {kind} for {corner}")
            base, rows = cdata[kind]
            R = [rows[0][:3], rows[1][:3], rows[2][:3]]
            T = rows[3][:3]
            det = (R[0][0] * (R[1][1] * R[2][2] - R[1][2] * R[2][1]) - R[0][1] * (R[1][0] * R[2][2] - R[1][2] * R[2][0])
                   + R[0][2] * (R[1][0] * R[2][1] - R[1][1] * R[2][0]))
            md = modelbin.Model(models[base])
            mats = {mid: lib.resolve(n, md.material_data[mid]) for mid, n in md.materials.items()}
            pieces = Pieces()
            left_tris[(kind, corner)] = {}
            lod0 = [m for m in md.meshes if "0" in m["levels"]]
            # the part's own colour (its largest mesh): a badge's background
            main = max(lod0, key=lambda m: len(list(md.triangles(m))))
            cp = src.caliper_paint if kind == "caliper" else None

            def repaint(mat, got):
                # registry caliper_paint "material", or "materials" (a list: the front and rear callipers' own bodies)
                if cp and mat.name.lower() in {n.lower() for n in cp.get("materials") or [cp["material"]]}:
                    return got[0], tuple(cp["rgb"]) + (255,)
                return got
            main_mat = mats.get(main["material"]) or Mat("?")
            bg = repaint(main_mat, brake_material(main_mat, kind))[1]
            for mi, m in enumerate(md.meshes):
                if "0" not in m["levels"]:
                    continue
                mat = mats.get(m["material"]) or Mat("?")
                fm4mat, sw = repaint(mat, brake_material(mat, kind))
                # pictures baked for FM4 into the swatch sheet: the rotor face (FM2023's disc picture) and
                # badges (their letters painted over the part's colour)
                to_sheet, remap, uvs = None, None, None
                eff = lib.params(md.material_data[m["material"]])
                # a sticker (carpaint_default\livery_sticker: the 2015 Cayman GTS's calliper "PORSCHE", por_badge_004)
                # keeps its picture, colour and alpha in one, under its own parameter: read as a badge without a
                # mask (drawn flat it was a white bar)
                sticker = ("livery_sticker" in mat.base.lower() and
                           eff.get(PARAM_STICKER_TEXTURE, (None, None))[0] == 6)
                if sticker:
                    eff = dict(eff)
                    eff[modelbin.PARAM_BASE_TEXTURE] = eff[PARAM_STICKER_TEXTURE]
                tex = eff.get(modelbin.PARAM_BASE_TEXTURE, (None, None))[1]
                # an FM7 calliper's lettering: a detail material with only an alpha mask
                # (the maker's name, 512 x 64) in its tint, no picture; drawn flat it
                # was a black rectangle on the calliper. FM2023's form of it is a badge
                # over a flat white base, painted the same way (badge_picture's ink)
                lettering = (src.reader is not None and not tex and PARAM_ALPHA_TEXTURE in eff
                             and "\\detail\\" in mat.base.lower())
                disc_face = disc is not None and disc.get("face") and mat.family == "rotor" and not tex
                if disc_face:
                    # registry brake_discs "face": the disc's drilled face as one picture over the resized disc (disc_picture)
                    # one strip serves both axles (the pattern follows the ring, whatever its size)
                    key = ("drilled disc",)
                    if key in atlas.images:
                        to_sheet = atlas.image(key)
                    else:
                        for n, (sw_, sh_) in enumerate(DISC_STRIPS):
                            pic = disc_picture(lib, eff, sw_, sh_, (disc["r_in"], disc["r_new"]))
                            try:
                                to_sheet = atlas.image(key, lambda: (sw_, sh_, pic))
                            except ConvError:
                                if n == len(DISC_STRIPS) - 1:
                                    raise
                                continue
                            report["drilled disc picture"] = f"{sw_} x {sh_} texels (round the disc x across the ring)"
                            break
                elif mat.family == "rotor" and tex:
                    key = ("rotor", tex)
                    if key in atlas.images:
                        to_sheet = atlas.image(key)
                    else:
                        pic = rotor_picture(lib, eff)
                        if pic is not None:
                            try:
                                to_sheet = atlas.image(key, lambda: (PICTURE, PICTURE, pic))
                            except ConvError:
                                # the livery layout and the outside badges leave no PICTURE square (the 2015
                                # Cayman GTS with its door lettering): the disc at half size
                                half = PICTURE // 2
                                small = bytearray(half * half * 4)
                                for j in range(half):
                                    for i in range(half):
                                        for k in range(4):
                                            small[(j * half + i) * 4 + k] = sum(
                                                pic[((2 * j + dy) * PICTURE + 2 * i + dx) * 4 + k]
                                                for dy in (0, 1) for dx in (0, 1)) // 4
                                to_sheet = atlas.image(key, lambda: (half, half, bytes(small)))
                                report["rotor picture"] = f"{half} texels (no room for {PICTURE} beside the livery)"
                elif ("\\badge\\" in mat.base.lower() and PARAM_ALPHA_TEXTURE in eff or sticker
                      # registry "brake_labels": a calliper's lettering as a `label\` material (the W16 hypercar's
                      # BUGATTI, label_metallic_ch1 with bug_emblem_002; flat it was a plain strip)
                      or src.brake_labels and "\\label\\" in mat.base.lower() and PARAM_ALPHA_TEXTURE in eff
                      # registry "brake_decals": the V6 hybrid's calliper shield (INT_doorTags,
                      # a wheel\mfr_wheel_badge_ch1 with fer_emblem_03's picture and a mask)
                      # and its screw heads (rivet_001, detail\screw_metallic_ch1, screw_027's
                      # round mask): flat they were squares
                      or src.brake_decals and PARAM_ALPHA_TEXTURE in eff and
                      any(k in mat.base.lower() for k in ("\\wheel\\mfr_wheel_badge", "\\detail\\screw"))
                      or lettering) and (tex or lettering):
                    ground = badge_ground(md, mats, m, lod0, kind, src.brake_ground_skip) or bg
                    if cp and ground == brake_material(main_mat, kind)[1]:
                        ground = bg                  # caliper_paint: the badge on the new paint
                    elif cp:
                        gm = next((mm for mm in mats.values() if brake_material(mm, kind)[1] == ground), None)
                        if gm is not None:
                            ground = repaint(gm, (None, ground))[1]
                    report.setdefault("brake badge grounds", []).append(f"{corner} {mat.name} on {tuple(ground)}")
                    key = ("badge", tex, tuple(ground))
                    ink = tuple(mat.colour) if mat.colour and (lettering or "flat_texture" in tex.lower()) else None
                    if ink is not None:
                        # one flat base serves many badges: the mask and the tint tell them apart
                        key += (eff.get(PARAM_ALPHA_TEXTURE, (None, None))[1], ink)
                    # The badge's UVs: whole tiles off 0..1 moved back (the front-engine GT's
                    # brembo at u 9..10, v -20..-19: the sheet's clamp drew it as one texel, a grey
                    # patch on the calliper), and a badge using only part of its texture (box:
                    # under half of it either way, a shared symbol sheet) gets only that part
                    uvq = [uv for tri in md.triangle_uvs(m, 0) for uv in tri]
                    ou = math.floor(sum(q[0] for q in uvq) / len(uvq))
                    ov = math.floor(sum(q[1] for q in uvq) / len(uvq))
                    bx = (max(0.0, min(q[0] for q in uvq) - ou), min(1.0, max(q[0] for q in uvq) - ou),
                          max(0.0, min(q[1] for q in uvq) - ov), min(1.0, max(q[1] for q in uvq) - ov))
                    box = bx if (bx[1] - bx[0] < 0.5 or bx[3] - bx[2] < 0.5) and bx[1] > bx[0] and bx[3] > bx[2] else None
                    # a label in its own colour (label_tint), the picture only its shape; a label without one keeps its
                    # picture's colours (wheel labels' rule)
                    tint = None
                    if "\\label\\" in mat.base.lower() and any(eff.get(h, (None,))[0] in (0, 1) for h in
                                                                (LABEL_TINT, LABEL_BASE_TINT, modelbin.PARAM_COLOUR)):
                        tint = tuple(_srgb(v) for v in label_tint(eff))
                    if not src.brake_badge_fixes:
                        ou, ov, box, tint = 0, 0, None, None          # as the frozen cars were built
                    if (ou, ov) != (0, 0) or box or tint:
                        key += (ou, ov, box, tint)
                    window = uvq if src.brake_badge_fit else None
                    if window:
                        key += (tuple(window),)
                    fit = {}
                    if key in atlas.images:
                        to_sheet = atlas.image(key)
                    else:
                        u_end = max(q[0] for q in uvq) - ou
                        if box:
                            u_end = (u_end - box[0]) / (box[1] - box[0])
                        got = badge_picture(lib, eff, ground, u_end, ink=ink, window=window, fit=fit, box=box, tint=tint,
                                            car_tex=car_tex, legacy=not src.brake_badge_fixes)
                        if got is not None:
                            try:
                                to_sheet = atlas.image(key, lambda: got)
                            except ConvError:
                                # no PICTURE-wide room beside the livery layout and the badges (a car whose rotor
                                # picture is already halved): the badge at half width
                                got = badge_picture(lib, eff, ground, u_end, size=PICTURE // 2, ink=ink, window=window,
                                                    fit=fit, box=box, tint=tint, car_tex=car_tex,
                                                    legacy=not src.brake_badge_fixes)
                                if got is not None:
                                    to_sheet = atlas.image(key, lambda: got)
                                    report["calliper badge"] = f"{got[0]} x {got[1]} texels (no room for {PICTURE} wide)"
                    if fit.get("scale"):
                        report.setdefault("brake badge fit", []).append(f"{corner} {mat.name} x{fit['scale']:.2f}")
                    if to_sheet and ((ou, ov) != (0, 0) or box):
                        to_sheet = (lambda f, ou, ov, b: lambda u, v: f(
                            (u - ou - b[0]) / (b[1] - b[0]) if b else u - ou,
                            (v - ov - b[2]) / (b[3] - b[2]) if b else v - ov))(to_sheet, ou, ov, box)
                    if to_sheet:
                        # The calliper's lettering runs along its arc, upright across it:
                        # the mirror (x) turns the letters over across the arc, i.e. in V
                        # (flipping U instead left them upside down, "-" before "NSX")
                        vs = [uv[1] for tri in md.triangle_uvs(m, 0) for uv in tri]
                        cv = min(vs) + max(vs)
                        remap = (lambda f, c: lambda u, v: f(u, c - v))(to_sheet, cv)
                if to_sheet and not disc_face:
                    uvs = md.triangle_uvs(m, 0)
                tris, srcs = [], []

                def frame(v):
                    car = [v[0] * R[0][k] + v[1] * R[1][k] + v[2] * R[2][k] + T[k] for k in range(3)]
                    d = [car[k] - tw[k] for k in range(3)]
                    # registry brakes_inboard_m: the corner's brakes that much further inboard (-side), the wheel's hub
                    # plane with them (build_wheel), so a dished face clears the calliper; the rear corners take
                    # wheel_rear's brakes_inboard_m when it has one (the rear wheel's own deeper face)
                    q = (d[0] - side * x0 - side * inboard, d[1] - shift[0], -(d[2] - shift[1]))
                    return disc[kind](q) if disc is not None else q
                # registry brake_badge_moves {calliper material: {"inward_m", "scale"}}: that badge moved toward the axle in
                # its own plane (about its centre, along the radius through it) and scaled there, so lettering placed
                # outside the wheel's spoke openings shows through them; unset, as the source places it
                move = src.brake_badge_moves.get(mat.name.lower()) if kind == "caliper" else None
                if move:
                    cp_ = [frame(v) for tri in md.triangles(m) for v in tri]
                    cy, cz = sum(q[1] for q in cp_) / len(cp_), sum(q[2] for q in cp_) / len(cp_)
                    cr = math.hypot(cy, cz)
                    ny, nz = cy - cy / cr * float(move.get("inward_m", 0.0)), cz - cz / cr * float(move.get("inward_m", 0.0))
                    ks = float(move.get("scale", 1.0))

                    def moved(q, cy=cy, cz=cz, ny=ny, nz=nz, ks=ks):
                        return (q[0], ny + (q[1] - cy) * ks, nz + (q[2] - cz) * ks)
                    rs = [math.hypot(ny + (q[1] - cy) * ks, nz + (q[2] - cz) * ks) for q in cp_]
                    report.setdefault("brake badge moves", []).append(
                        f"{corner} {mat.name}: centre r {cr:.4f} -> {math.hypot(ny, nz):.4f}, x {ks:g}, now r "
                        f"{min(rs):.4f}-{max(rs):.4f}")
                for tri in md.triangles(m):
                    p = [frame(v) for v in tri]
                    if move:
                        p = [moved(q) for q in p]
                    order = (0, 2, 1) if det > 0 else (0, 1, 2)
                    t = Tri(tuple(p[i] for i in order), mat)
                    src_uv = None
                    if disc_face:
                        # polar over the strip (disc_uv)
                        t.uv = tuple(to_sheet(u, v) for u, v in disc_uv(t.p, disc["r_in"], disc["r_new"]))
                    elif uvs is not None:
                        uv = next(uvs)
                        src_uv = tuple(uv[i] for i in order)
                        t.uv = tuple(to_sheet(*q) for q in src_uv)
                    tris.append(t)
                    srcs.append(src_uv)
                smooth_normals_subset(tris, tris)
                pieces.put(f"{kind}{corner}", fm4mat, sw, mi, [0], tris)
                left_tris[(kind, corner)][(fm4mat, sw, mi)] = (tris, srcs, remap)
                counts[f"{kind}{corner}"] += len(tris)
            out[f"{media.lower()}_{kind}{corner.lower()}_lod0.carbin"] = brake_file(
                pieces, f"{kind}{corner}", templates[f"{kind}{corner.lower()}"], atlas)
    car_tex.close()
    report["brakes"] = "FM2023's own (right side mirrored from the left): " + ", ".join(
        f"{k} {v}" for k, v in counts.items())
    return out


def brake_file(pieces, name, template, atlas):
    """One FM4 brake model: a single LOD0 part with 16-bit indices, in the donor's file head."""
    part = make_part(name, pieces.subsections({0})[name], True, Counter(), atlas, index32=False, damage=False)
    tmpl = carbin.Carbin.parse(template)
    c = model3car.make_model(tmpl, [part], [0])
    c.kind, c.head = tmpl.kind, tmpl.head
    data = c.to_bytes()
    probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4)
    if probs:
        raise ConvError(f"{name}: fails FM4's checks: {probs[:3]}")
    return data


def donor_axles(f, donor_id):
    """(axle midpoint z in model space, wheel centre y, [(x, y, z model, front)]) of the donor's wheels
    (CarPartPositions 5-8, physics space: model z = -z)."""
    w = f.execute("SELECT PartId, PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND "
                  "PartId BETWEEN 5 AND 8", (donor_id,)).fetchall()
    zs = sorted({round(-r[3], 4) for r in w})
    return (zs[0] + zs[-1]) / 2, sum(r[2] for r in w) / len(w), [(r[1], r[2], -r[3], r[3] > 0) for r in w]


def thumbnail(items_tris, wheels, f, donor_id):
    """FM4's 768 x 288 car-select picture drawn from LOD1 (model3car.py's rasteriser and framing), the paint
    shown in the NSX's Curva Red until FM4's own garage render replaces it."""
    def show(sw):
        if sw == PAINT:
            return (150, 16, 20)
        if sw[3] == 0:                       # clear glass
            return (30, 40, 52)
        return sw[:3]
    items = [(t.p, show(sw), t.fn) for t, sw in items_tris if t.fn is not None]
    dcar = f.execute("SELECT FrontTireWidthMM, FrontTireAspect, FrontWheelDiameterIN, RearTireWidthMM, "
                     "RearTireAspect, RearWheelDiameterIN FROM Data_Car WHERE Id=?", (donor_id,)).fetchone()
    for x, y, z, front in wheels:
        w_mm, asp, rim = dcar[0:3] if front else dcar[3:6]
        r = rim * 0.0254 / 2 + w_mm / 1000 * asp / 100
        out_x = x + (w_mm / 2000) * (1 if x > 0 else -1)
        nx = (1.0 if x > 0 else -1.0, 0.0, 0.0)
        seg = 28
        for i in range(seg):
            a0, a1 = 2 * math.pi * i / seg, 2 * math.pi * (i + 1) / seg
            for rad, col in ((r, (22, 22, 22)), (r * 0.66, (120, 120, 124))):
                c = (out_x + 0.002 * (rad < r) * nx[0], y, z)
                p0 = (c[0], y + rad * math.sin(a0), z + rad * math.cos(a0))
                p1 = (c[0], y + rad * math.sin(a1), z + rad * math.cos(a1))
                tri = (c, p0, p1) if dot(cross(vsub(p0, c), vsub(p1, c)), nx) > 0 else (c, p1, p0)
                items.append((tri, col, nx))
    atlas = (bytes(4), 1)
    allp = [p for it in items for p in it[0]]
    out = bytearray(768 * 288 * 4)

    def view_image(view, W, H, fit):
        d = model3car.norm(view)
        r = model3car.norm(model3car.cross(model3car.vscale(d, -1.0), (0.0, 1.0, 0.0)))
        u = model3car.cross(r, model3car.vscale(d, -1.0))
        xs = [model3car.dot(p, r) for p in allp]
        ys = [model3car.dot(p, u) for p in allp]
        place = fit(min(xs), max(xs), min(ys), max(ys))
        return model3car.rasterise(items, [atlas], view, 2 * W, 2 * H, place)

    def fit34(x0, x1, y0, y1):
        s = 2 * 505.0 / (x1 - x0)
        return lambda sx, sy: (2 * 50 + (sx - x0) * s, 2 * 279 - (sy - y0) * s)
    big = model3car.half_rgba(view_image((1.0, 0.42, -1.25), 608, 288, fit34), 1216, 576)
    for y in range(288):
        out[y * 768 * 4:(y * 768 + 608) * 4] = big[y * 608 * 4:(y + 1) * 608 * 4]

    def fitside(x0, x1, y0, y1):
        s = 2 * 171.0 / (x1 - x0)
        return lambda sx, sy: (2 * 59 + (sx - x0) * s, 2 * 144 - (sy - y0) * s)
    side = model3car.half_rgba(view_image((1.0, 0.0, 0.0), 288, 160, fitside), 576, 320)
    for y in range(160):
        for x in range(288):
            o = (y * 288 + x) * 4
            xr, yr = 608 + y, 287 - x
            q = (yr * 768 + xr) * 4
            out[q:q + 4] = side[o:o + 4]
    return out


def load_registry(path=REGISTRY):
    """newer_cars.json, with cars when that file is there (newer_registry.py)."""
    if Path(path) == REGISTRY:
        return newer_registry.load()
    return json.loads(Path(path).read_text(encoding="utf-8"))


def fm4_db():
    """FM4's effective database (model3car.fm4_db) plus the makes FM4ever adds (hzmakes.py, shipped in the shared
    strings pack), so a port can be of one (the 2017 Alpine A110: Alpine 109), as hzcar_db.fm4_db gives the Horizon
    ports.  The added rows change nothing for a car of FM4's own makes."""
    db = model3car.fm4_db()
    makes = hzmakes.makes_of(hzmakes.load_registry())
    if makes:
        hzmakes.apply(db, makes)
    return db


def save_registry(reg, path=REGISTRY):
    # LF as the repository keeps it (write_text's default newline is CRLF on Windows).  json.dumps writes every
    # array one item a line: hand-compacted arrays in other entries come back expanded, so check the diff.  Each car
    # goes back to the file it came from (newer_registry.save)
    if Path(path) == REGISTRY:
        return newer_registry.save(reg)
    Path(path).write_text(json.dumps(reg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def entry_of(reg, media):
    for c in reg["cars"]:
        if c["media"].lower() == media.lower():
            return c
    raise SystemExit(f"{media} is not in {REGISTRY.name}")


def cmd_allocate(args):
    """Fill missing ids: car id from FM4's unused ids (1500-1637, then the highest free below 1500) that no
    FM4 car, Horizon port, arcade car or donor game uses; offer from 3101 up; package / offer id
    4D530910480 + car id; mapping id = car id * 10; names IDS_DisplayName_<id> / IDS_ModelShort_<id> unless
    their key is taken (model3car.py allocate's scheme)."""
    import hzcar_db
    import hzstrings
    reg = load_registry()
    ports = json.loads((HERE / "horizon_ports.json").read_text(encoding="utf-8"))
    arcade = json.loads((HERE / "arcade_cars.json").read_text(encoding="utf-8"))["cars"]
    f = model3car.fm4_db()
    taken = {r[0] for r in f.execute("SELECT Id FROM Data_Car")}
    taken |= {c.get("car_id") for c in ports["cars"]} | {c.get("horizon_id") for c in ports["cars"]}
    taken |= {c.get("car_id") for c in arcade}
    for g in hzcar_db.GAMES:
        ns = argparse.Namespace(hz_db=str(hzcar_db.default_hz_db()), hz_patches=None, fm3_root=None, fh2_root=None)
        if hzcar_db.donor_present(ns, g):
            try:
                h, _ = hzcar_db.donor_db(ns, g)
                taken |= {r[0] for r in h.execute("SELECT Id FROM Data_Car")}
            except Exception as e:                                  # noqa: BLE001
                print(f"  {g}: database not read ({e}); its ids not checked")
    offers = {r[0] for r in f.execute("SELECT PubOfferingID FROM ContentOffers")}
    offers |= {c.get("offer") for c in ports["cars"]} | {c.get("offer") for c in arcade} | {4000, 4001}
    # the development-only cars' ids stay taken whether or not FM4EVER_DEV_CARS loads them (newer_registry.py)
    have = {c["media"].lower() for c in reg["cars"]}
    dev = [c for c in newer_registry.dev_cars(reg["cars"]) if c["media"].lower() not in have]
    taken |= {c.get("car_id") for c in dev}
    offers |= {c.get("offer") for c in dev}
    keys = set()
    for z in hzstrings.fm4_string_zips(DATA / "horizon" / "fm4dlc")[:1]:
        from fzip import FZip
        zz = FZip(z[1])
        for i in zz.infos(["*/Data_Car.str"]):
            keys |= set(hzstrings.strtable.StrTable(zz.read(i)).entries)
        zz.close()
    for c in ports["cars"] + arcade:
        keys |= {hzstrings.strtable.key_hash(n) for n in c.get("string_names", [])}
    changed = False
    offer = 3101
    for c in reg["cars"]:
        if not c.get("car_id"):
            pool = [i for i in list(range(1500, 1638)) + list(range(1499, 999, -1))
                    if i not in taken and i not in {x.get("car_id") for x in reg["cars"]}]
            c["car_id"] = pool[0]
            changed = True
        taken.add(c["car_id"])
        while offer in offers or offer in {x.get("offer") for x in reg["cars"] if x is not c}:
            offer += 1
        if not c.get("offer"):
            c["offer"] = offer
            changed = True
        offer = max(offer, c["offer"]) + 1
        for k, v in (("offer_id", f"{0x4D53091048000000 | c['car_id']:016X}"),
                     ("package", f"{0x4D53091048000000 | c['car_id']:016x}"), ("mapping_id", c["car_id"] * 10)):
            if not c.get(k):
                c[k] = v
                changed = True
        if not c.get("string_names"):
            names = []
            for prefix in ("IDS_DisplayName_", "IDS_ModelShort_"):
                for suffix in [""] + [f"_A{i}" for i in range(1, 50)]:
                    n = f"{prefix}{c['car_id']}{suffix}"
                    if hzstrings.strtable.key_hash(n) not in keys:
                        keys.add(hzstrings.strtable.key_hash(n))
                        names.append(n)
                        break
            c["string_names"] = names
            changed = True
        print(f"{c['media']}: car {c['car_id']}, offer {c['offer']}, package {c['package']}, mapping {c['mapping_id']}, "
              f"names {c['string_names']}")
    if changed and args.write:
        save_registry(reg)
        print(f"registry updated: {REGISTRY}")
    elif changed:
        print("not written (add --write)")
    return 0


def rim_grips(cockpit):
    """(x, y, z) model space: the midpoint of the steering wheel rim's 9 and 3 o'clock (the mean of the
    `steering_wheel` part's LOD0 points within 1 cm of its least / greatest x), or None."""
    cb = carbin.Carbin.parse(cockpit)
    for p in cb.model.parts:
        if p.name != "steering_wheel" or not p.pool_lod0.count:
            continue
        o = struct.unpack(">9f", p.xform)
        mx = math.sqrt(sum(v * v for v in o[6:9]))
        pts = []
        for i in range(p.pool_lod0.count):
            x, y, z, s = struct.unpack_from(">4h", p.pool_lod0.data, i * p.pool_lod0.stride)
            k = s / 32767 * mx / 32767
            pts.append((x * k + o[0], y * k + o[1], z * k + o[2]))
        lo, hi = min(q[0] for q in pts), max(q[0] for q in pts)
        sides = [[q for q in pts if abs(q[0] - edge) < 0.01] for edge in (lo, hi)]
        return tuple(sum(sum(q[k] for q in side) / len(side) for side in sides) / 2 for k in range(3))
    return None


# Where FM4 puts the hood (bonnet) camera [V: windscreen_base on the 260 of FM4's own disc cars with a
# `glassF` part against their CameraOverrides, FM4ever; had 0.236 / -0.015 from 56 cars measured over the
# whole screen's width]: CCamHood stands at (0, HOOD_CAM_FIXED[0] + CamHoodHeightOffset, HOOD_CAM_FIXED[1] +
# CamHoodZOffset) in the car's frame (+z forward: model z negated), and FM4's artists put it a fixed way from
# the windscreen's base: HOOD_CAM_UP above it (median; MAD 1.9 cm) and HOOD_CAM_FWD ahead (2.9 cm behind; MAD
# 4.8 cm), HOOD_CAM_BAND their 10th..90th percentiles. The donor's pair fits the donor's windscreen: kept on
# another body the camera sat 0.10-0.25 m behind or ahead of the port's screen on about ten ports. FM2023's
# car files hold no camera at all (its Locators.xml carLocator_hood is the bonnet's pin). HOOD_CAM_COLUMNS:
# FM4's own range of the two columns (501 of its 503 rows; a value outside is clamped and said)
HOOD_CAM_FIXED = (0.45, 0.6)
HOOD_CAM_UP, HOOD_CAM_FWD = 0.215, -0.029
HOOD_CAM_BAND = ((0.182, 0.265), (-0.123, 0.128))
HOOD_CAM_COLUMNS = {"CamHoodHeightOffset": (0.235, 0.866), "CamHoodZOffset": (-0.6, 0.978)}
HOOD_CAM_GLASS_X = 0.45              # the windscreen's points this near the centre line (a wide screen's corners curve down)
HOOD_CAM_GLASS_LOW = 0.04            # its lowest this many metres: the base
# the near (FollowLow) and far (FollowHigh) chase cameras' CameraOverrides columns (registry chase_camera)
CHASE_CAM_COLUMNS = ("CamFollowLowHeightOffset", "CamFollowLowRadiusOffset", "CamFollowLowTargetYOffset",
                     "CamFollowHighHeightOffset", "CamFollowHighRadiusOffset", "CamFollowHighTargetYOffset")


def windscreen_base(carbins):
    """(y, forward) of the built windscreen's base (model space; forward = -z): the LOD0 points of the `glassF` part within
    HOOD_CAM_GLASS_X of the centre line, those within HOOD_CAM_GLASS_LOW of the lowest, averaged; from the first of
    `carbins` (built .carbin bytes: the cockpit file, then LOD0) that has such a part; or None."""
    for data in carbins:
        if not data:
            continue
        for p in carbin.Carbin.parse(data).model.parts:
            if p.name.lower() != "glassf" or not p.pool_lod0.count:
                continue
            o = struct.unpack(">9f", p.xform)
            mx = math.sqrt(sum(v * v for v in o[6:9]))
            pts = []
            for i in range(p.pool_lod0.count):
                x, y, z, s = struct.unpack_from(">4h", p.pool_lod0.data, i * p.pool_lod0.stride)
                k = s / 32767 * mx / 32767
                q = (x * k + o[0], y * k + o[1], z * k + o[2])
                if abs(q[0]) < HOOD_CAM_GLASS_X:
                    pts.append(q)
            if not pts:
                continue
            low = min(q[1] for q in pts)
            base = [q for q in pts if q[1] < low + HOOD_CAM_GLASS_LOW]
            return (sum(q[1] for q in base) / len(base), -sum(q[2] for q in base) / len(base))
    return None


def own_dash(zp, media, report, paths=False, arcs=False, static_defaults=False, curves=False):
    """{file: bytes} of digitalgauge\\: the FM2023 car's own dash page (UI\\<MediaName>.xaml) as an FM4 scene with
    its textures (xamldash.py).  Nothing of another car is used.
    A page that does not convert stops the build (the registry's "dash": "borrowed" is the fallback).
    paths: registry dash_paths, the page's polygons as bands; arcs: registry dash_arcs, its ed:Arc rings;
    static_defaults: registry dash_static_texts, static texts' words as the .fbf default text; curves: registry dash_curves,
    the page's other Paths (curved outlines) drawn as pictures its storyboards show and hide."""
    import anark
    import xamldash
    try:
        text, tex = xamldash.car_page(zp)
        b, conv, page = xamldash.convert(text, media, tex, paths, arcs, static_defaults, curves=curves)
        files = b.build()
    except (xamldash.PageError, anark.SceneError) as e:
        raise ConvError(f"the FM2023 dash page does not convert ({e}); set \"dash\": \"borrowed\" for this car")
    probs = anark.check_built(files, media, static_defaults)
    if probs:
        raise ConvError("the converted dash fails its checks: " + "; ".join(probs))
    cfg = conv["config"]
    report["digital dash"] = (
        f"the car's own: FM2023's page {page.width:g} x {page.height:g} as an FM4 scene ({len(files)} files, "
        f"{sum(len(v) for v in files.values()):,} bytes); " +
        ", ".join(f"{v} {k}" for k, v in conv["converted"].items()) + "; driven: " +
        ", ".join(f"{{Binding {k}}} -> {v}" for k, v in conv["bindings"].items()) +
        f"; LONG_MAX_TACH {cfg.get('MaxRpm')}, {'mph' if cfg.get('UseMPH') == 'True' else 'km/h'}, "
        f"{'F' if cfg.get('UseDegreesF') == 'True' else 'C'}")
    if conv["left out"]:
        report["digital dash left out"] = ", ".join(f"{k} ({v})" for k, v in conv["left out"].items())
    if conv.get("notes"):
        report["digital dash notes"] = "; ".join(conv["notes"])
    return files


def borrowed_dash(media):
    """{file: bytes} of digitalgauge\\: DASH_DONOR's dash scene and textures, self-contained under `media`.
    The .fbf names its textures by absolute path (GAME:\\MEDIA\\CARS\\<car>\\DIGITALGAUGE\\<car>_*.TGA, 24
    times in the LFA's); the textures are copied and the paths renamed, so nothing is read from another car's
    folder (a missing file crashed the dealership before).  The names are the same length."""
    import hzdash
    from fzip import FZip
    old, new = DASH_DONOR.upper().encode(), media.upper().encode()
    if len(old) != len(new):
        raise ConvError(f"dash donor {DASH_DONOR} and {media} differ in length: the .fbf has no size fields "
                        f"to fix")
    z = FZip(DATA / "extracted" / "disc1" / "media" / "cars" / f"{DASH_DONOR.lower()}.zip")
    out = {}
    for info in z.infos():
        rel = info.filename.lower()
        if not rel.startswith("digitalgauge/"):
            continue
        name = rel.split("/", 1)[1].replace(DASH_DONOR.lower(), media.lower())
        data = z.read(info)
        if name.endswith(".fbf"):
            data = data.replace(old, new)
        elif old in data.upper():
            raise ConvError(f"{rel}: names {DASH_DONOR} outside the .fbf")
        out[name] = data
    z.close()
    fbf = out.get(f"dash_{media.lower()}.fbf")
    if fbf is None or old in fbf.upper():
        raise ConvError(f"{DASH_DONOR}'s dash: no .fbf, or its name left in it")
    refs = hzdash.texture_refs(fbf)
    missing = [r for r in refs if r[0].upper() != media.upper() or f"{r[1].lower()}.xds" not in out]
    if not refs or missing:
        raise ConvError(f"the dash loads textures it does not ship: {missing[:3] or 'none found'}")
    return out


# The NSX's own tach on the borrowed scene (option 1, a reskin).  The LFA's
# scene draws its tach face (`<car>_speedo`, 512 square) over a needle that shows only through the face's
# clear band, the needle turned by a rotation track on its pivot (hzdash.rotation_tracks).  FM2023's NSX
# dash (UI\<MediaName>.xaml) is the same idea: the face `tach_alpha` (804 x 475, RGBA) with a clear band,
# an orange fill and a short red needle behind / over it, the needle turned -179.832 to +87.67 degrees over
# the tach (MaxRpm 9000).  So the NSX's face is drawn into the LFA's face texture, its band on the LFA's
# band, the LFA's needle recoloured to the NSX's red, its track set to the NSX's sweep, and the LFA's
# peak-rpm needle cleared (the NSX's config: HasTachMem False).  Kept from the LFA: the side gauges (water /
# oil temperature, fuel, oil pressure), the texts and their places, the redline glow.
LFA_DIAL_CENTRE = (255.3, 254.6)   # the LFA face's centre (texels): circle fit of its white inner ring, r 145
LFA_BAND = (141.0, 212.0)          # the LFA face's clear band (radial alpha profile: 255 inside 138, 25-72 to
                                   # 204, 255 from 216)
LFA_TRACK_END = 1050               # the LFA's needle tracks' last key time (= its torque curve's 10,500 rpm / 10)
# Past the tach's last mark the NSX's face carries its side gauges (temperature H / C, SH-AWD), which the
# round crop would cut through: black from 3 degrees past the last mark to 327 degrees from the 0 mark
# (clockwise; the 9's tick ends 1.5 degrees past it, the H starts about 4 past, the "x1000r/min" label at 330)
DASH_GAP = (3.0, 327.0)


def _dxt5_rect(rgba, w, h):
    """Linear DXT5 blocks (GPU byte order) of a w x h RGBA image (model3car's block encoder)."""
    wb, hb = w // 4, h // 4
    out = bytearray(wb * hb * 16)
    for by in range(hb):
        for bx in range(wb):
            px, al = [], []
            for j in range(4):
                o = ((by * 4 + j) * w + bx * 4) * 4
                for i in range(4):
                    px.append(tuple(rgba[o + 4 * i:o + 4 * i + 3]))
                    al.append(rgba[o + 4 * i + 3])
            out[(by * wb + bx) * 16:(by * wb + bx + 1) * 16] = model3car._bc3_alpha(al) + model3car._bc1_colour(px)
    return out


def xds_replace(template, rgba):
    """An FM4 .xds (DXT5, one level, the template's size, header, tiling) holding `rgba`."""
    x = xds.Xds(template)
    f = x.fetch
    if x.fmt is None or x.fmt[4] != "dxt5" or f.mip_max != 0:
        raise ConvError(f"dash texture: {x.format_name}, {f.mip_max + 1} levels; only one-level DXT5 handled")
    return x._with_linear_blocks(_dxt5_rect(rgba, f.width, f.height))


# A texture 16 texels wide sits in the packed-mip tile at block column 4 [V: the LFA's 16 x 256 needles: in
# their 32-block-pitch tiled level every non-zero block lies in columns 4-7, rows 0-63; xds.py's decode,
# which reads column 0, gives an empty picture]
PACKED_16_COLUMN = 4


def packed16(template):
    """(Xds, raw GPU-order tiled bytes, linear 32-block-wide blocks) of a 16-texel-wide packed DXT5 .xds."""
    x = xds.Xds(template)
    f = x.fetch
    if not (f.packed_mips and f.width == 16 and x.fmt and x.fmt[4] == "dxt5"):
        raise ConvError(f"dash texture {f.width} x {f.height}: not a 16-wide packed DXT5 texture")
    raw = xds.endian_swap(template[xds.HEADER_SIZE:], f.endian)
    hb = len(raw) // (32 * 16)
    lin = xds.untile(raw, 32, hb, 32, 16)
    for by in range(hb):
        for bx in range(32):
            if any(lin[(by * 32 + bx) * 16:(by * 32 + bx + 1) * 16]) and not (
                    PACKED_16_COLUMN <= bx < PACKED_16_COLUMN + 4 and by < f.height // 4):
                raise ConvError("16-wide dash texture: data outside the expected packed position")
    return x, raw, lin, hb


def packed16_rgba(template):
    x, raw, lin, hb = packed16(template)
    h = x.fetch.height
    sub = b"".join(lin[(by * 32 + PACKED_16_COLUMN) * 16:(by * 32 + PACKED_16_COLUMN + 4) * 16] for by in range(h // 4))
    return bytes(xds.apply_swizzle(xds.decode_blocks(sub, "dxt5", 4, h // 4), x.fetch.swizzle))


def packed16_replace(template, rgba):
    x, raw, lin, hb = packed16(template)
    h = x.fetch.height
    blocks = _dxt5_rect(rgba, 16, h)
    for by in range(h // 4):
        o = (by * 32 + PACKED_16_COLUMN) * 16
        lin[o:o + 64] = blocks[by * 64:(by + 1) * 64]
    xds.tile_into(raw, lin, 32, hb, 32, 16)
    return template[:xds.HEADER_SIZE] + bytes(xds.endian_swap(raw, x.fetch.endian))


def xaml_tach(text):
    """The FM2023 dash page's tach: {sweep (degrees, clockwise), max rpm, face texture name, face centre and
    the needle's radial span (face texels)} from its XAML: the "Tach" storyboard's Needle keys, the
    DigitalGaugeConfig's MaxRpm, the Tach canvas's Tach_Alpha image and Needle (pivot = its
    RenderTransformOrigin)."""
    import xml.etree.ElementTree as ET
    root = ET.fromstring(text)

    def local(e):
        return e.tag.rsplit("}", 1)[-1]

    def attr(e, name):
        for k, v in e.attrib.items():
            if k.rsplit("}", 1)[-1] == name or k.endswith("." + name):
                return v
        return None
    keys = None
    max_rpm = None
    for e in root.iter():
        if local(e) == "DigitalGaugeConfig":
            max_rpm = float(attr(e, "MaxRpm"))
        if local(e) == "Storyboard" and attr(e, "Key") == "Tach":
            for a in e:
                if attr(a, "TargetName") == "Needle":
                    keys = [float(attr(k, "Value")) for k in a]
    canvas = next(e for e in root.iter() if local(e) == "Canvas" and attr(e, "Name") == "Tach")
    cx, cy = float(attr(canvas, "Left")), float(attr(canvas, "Top"))
    face = next(e for e in canvas if attr(e, "Name") == "Tach_Alpha")
    needle = next(e for e in canvas if attr(e, "Name") == "Needle")
    fx, fy = cx + float(attr(face, "Left")), cy + float(attr(face, "Top"))
    nw, nh = float(attr(needle, "Width")), float(attr(needle, "Height"))
    ox, oy = (float(v) for v in attr(needle, "RenderTransformOrigin").split(","))
    px, py = cx + float(attr(needle, "Left")) + ox * nw, cy + float(attr(needle, "Top")) + oy * nh
    if not keys or max_rpm is None:
        raise ConvError("the dash page has no Tach storyboard for its Needle, or no MaxRpm")
    src = attr(face, "Source").rsplit("/", 1)[-1].rsplit(".", 1)[0]
    return {"sweep": keys[-1] - keys[0], "max_rpm": max_rpm, "face": src, "centre": (px - fx, py - fy),
            "band": (oy * nh - nh, oy * nh)}


def dash_reskin(files, zp, media, max_rpm, report):
    """The borrowed dash's files ({name: bytes}) with the FM2023 car's own tach (see LFA_BAND)."""
    import hzdash
    low = media.lower()
    page = next((d for r, d in modelbin.entries(str(zp), ("UI/*.xaml",))), None)
    if page is None:
        raise ConvError("the FM2023 car has no UI\\<MediaName>.xaml dash page")
    tach = xaml_tach(page.decode("utf-8-sig", "replace"))
    if abs(tach["max_rpm"] - max_rpm) > 1:
        # FM4 runs the needle over the torque curve's range [I]; the page's sweep covers its own MaxRpm
        raise ConvError(f"the dash page's MaxRpm {tach['max_rpm']:.0f} is not the torque curve's {max_rpm:.0f} "
                        f"rpm: the needle would misread")
    got = next((d for r, d in modelbin.entries(str(zp), (f"UI/textures/{tach['face']}.swatchbin",))), None)
    nd = next((d for r, d in modelbin.entries(str(zp), (f"UI/textures/{low}_needle.swatchbin",))), None)
    if got is None or nd is None:
        raise ConvError(f"no UI\\textures\\{tach['face']} or {low}_needle in the FM2023 car")
    fw, fh, face = modelbin.swatch_rgba(got)
    # the face: its band onto the LFA's band (outer edges matched), its centre (the speed / gear page FM2023
    # draws there) black, outside the band the LFA's own texels (its side gauges' end labels)
    name = f"{low}_speedo.xds"
    lw, lh, lfa = xds.Xds(files[name]).decode_rgba()
    s = LFA_BAND[1] / tach["band"][1]
    inner, outer = tach["band"][0] * s - 2, LFA_BAND[1] + 6
    ncx, ncy = tach["centre"]
    out = bytearray(lfa)
    for y in range(lh):
        for x in range(lw):
            dx, dy = x + 0.5 - LFA_DIAL_CENTRE[0], y + 0.5 - LFA_DIAL_CENTRE[1]
            r = math.hypot(dx, dy)
            o = (y * lw + x) * 4
            if r >= outer:
                continue
            # clockwise angle from straight down (the 0 mark)
            phi = math.degrees(math.atan2(-dx, dy)) % 360.0
            if r < inner or tach["sweep"] + DASH_GAP[0] < phi < DASH_GAP[1]:
                out[o:o + 4] = b"\x00\x00\x00\xff"
                continue
            sx, sy = ncx + dx / s - 0.5, ncy + dy / s - 0.5          # bilinear on the NSX's face
            x0, y0 = int(math.floor(sx)), int(math.floor(sy))
            ax, ay = sx - x0, sy - y0
            acc = [0.0] * 4
            for (xx, yy, wgt) in ((x0, y0, (1 - ax) * (1 - ay)), (x0 + 1, y0, ax * (1 - ay)),
                                  (x0, y0 + 1, (1 - ax) * ay), (x0 + 1, y0 + 1, ax * ay)):
                xx, yy = min(fw - 1, max(0, xx)), min(fh - 1, max(0, yy))
                q = (yy * fw + xx) * 4
                for k in range(4):
                    acc[k] += face[q + k] * wgt
            out[o:o + 4] = bytes(round(v) for v in acc)
    files[name] = xds_replace(files[name], bytes(out))
    # the needle: the LFA's shape, the NSX needle's red (its opaque texels' mean where red leads), the LFA's
    # white tip glow kept
    nw_, nh_, npx = modelbin.swatch_rgba(nd)
    reds = [npx[i:i + 3] for i in range(0, len(npx), 4) if npx[i + 3] > 200 and npx[i] > npx[i + 1] + 60]
    red = tuple(sum(c[k] for c in reds) // len(reds) for k in range(3)) if reds else (248, 32, 32)
    name = f"{low}_needle.xds"
    lfa_needle = bytearray(packed16_rgba(files[name]))
    for i in range(0, len(lfa_needle), 4):
        w = min(lfa_needle[i:i + 3]) / 255.0                      # the white glow
        lfa_needle[i:i + 3] = bytes(round(red[k] * (1 - w) + 255 * w) for k in range(3))
    files[name] = packed16_replace(files[name], bytes(lfa_needle))
    name = f"{low}_needle_memory.xds"
    files[name] = packed16_replace(files[name], bytes(16 * xds.Xds(files[name]).fetch.height * 4))
    # the needle tracks: the page's sweep over the LFA's timeline
    bgf = f"dash_{low}.bgf"
    files[bgf] = hzdash.set_rotation_sweep(files[bgf], -math.radians(tach["sweep"]), LFA_TRACK_END)
    report["dash reskin"] = (f"the FM2023 page's tach face {tach['face']} ({fw} x {fh}, band "
                             f"{tach['band'][0]:.0f}-{tach['band'][1]:.0f} at {s:.3f} onto the LFA's "
                             f"{LFA_BAND[0]:.0f}-{LFA_BAND[1]:.0f}), the needle red {red}, the peak needle "
                             f"cleared, the needle tracks {tach['sweep']:.2f} degrees over 0-{tach['max_rpm']:.0f} "
                             f"rpm (the LFA's 255 over 0-10,500)")
    return files


# ----------------------------------------------------------------------------------------------
# The real car's physics (registry "physics")

def torque_curve(f, t, redline):
    """[(rpm, N m)] every 100 rpm from 0 to t["max_rpm"]: the system (engine + electric) torque at the crank,
    the one engine FM4 has room for.  Engine: t["engine_nm"] over engine_nm_rpm, then t["engine_kw"] (its
    rated power from engine_kw_rpm[0]); below engine_nm_rpm[0] (unpublished) the shape of FM4's own curve of
    low_rpm_shape_from from 0 to its torque peak (FM4's twin-turbo template: 0.606 at 0 rpm, 0.962 at 80 %).
    Electric: the crank motor's motor_crank_nm, at most electric_kw (the system's rated power less the
    engine's).  The sum capped at system_nm; over the redline falling by over_redline_drop_per_100rpm per
    100 rpm (FM4's curves past the redline: the GT-R '10's falls about 2 % per 100 rpm)."""
    sm = t["low_rpm_shape_from"]
    cid = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sm,)).fetchone()[0]
    cam = f.execute("SELECT c.TorqueCurveMaxRPM, c.NumRPMEntriesArray, c.TorqueCurveFullThrottleID FROM "
                    "List_UpgradeEngineCamshaft c JOIN List_UpgradeEngine u ON u.EngineID=c.EngineID AND u.IsStock=1 "
                    "WHERE u.Ordinal=? AND c.IsStock=1", (cid,)).fetchone()
    cols = [r[1] for r in f.execute("PRAGMA table_info(List_TorqueCurve)")]
    tc = dict(zip(cols, f.execute("SELECT * FROM List_TorqueCurve WHERE TorqueCurveID=?", (cam[2],)).fetchone()))
    step = cam[0] / (cam[1] - 1)
    vals = [tc[f"v{i}"] for i in range(int(cam[1]))]
    pk = vals.index(max(vals[:-1]))
    shape = vals[:pk + 1]

    def low(x):                                       # FM4's shape, 0 .. 1 of its torque-peak rpm
        i = x * pk
        j = min(int(i), pk - 1)
        return shape[j] + (shape[j + 1] - shape[j]) * (i - j)
    r0, r1 = t["engine_nm_rpm"]
    # power_peak_rpm (an engine whose torque plateau ends well before its power peak, the Cayman GTS's 380 N m to
    # 5,800 rpm and 250 kW at 7,400): from the plateau's end the torque falls linearly to the rated power's torque at
    # that rpm, then the power holds; without it the curve takes min(torque, power) and reaches the rated power
    # where the two meet (6,283 rpm on the GTS)
    pp = t.get("power_peak_rpm")
    t_pp = t["engine_kw"] * 1000 / (pp * math.pi / 30) if pp else None

    def system(rpm):
        w = rpm * math.pi / 30
        if pp and rpm >= r0:
            eng = (t["engine_nm"] if rpm <= r1 else
                   t["engine_nm"] + (t_pp - t["engine_nm"]) * (rpm - r1) / (pp - r1) if rpm < pp else
                   t["engine_kw"] * 1000 / w)
        else:
            eng = t["engine_nm"] * low(rpm / r0) if rpm < r0 else min(t["engine_nm"], t["engine_kw"] * 1000 / w)
        ele = t["motor_crank_nm"] if w == 0 else min(t["motor_crank_nm"], t["electric_kw"] * 1000 / w)
        return min(t["system_nm"], eng + ele)
    out = []
    for i in range(int(t["max_rpm"] // 100) + 1):
        rpm = i * 100.0
        v = system(min(rpm, redline))
        if rpm > redline:
            v *= max(0.0, 1 - t["over_redline_drop_per_100rpm"] * (rpm - redline) / 100)
        out.append((rpm, v))
    peak_kw = max(v * r * math.pi / 30 for r, v in out if r <= redline) / 1000
    if abs(peak_kw - t["system_kw"]) > 0.002 * t["system_kw"]:
        raise ConvError(f"torque curve: peak {peak_kw:.1f} kW, the system's rated {t['system_kw']} kW")
    return out, (sm, step * pk)


def wheel_corners(src, tyres, track=None):
    """{PartId: (x, y, z) physics space} of CarPartPositions 5-8 (5 LF, 6 RF, 7 RR, 8 LR, as the donor's
    signs say) from FM2023's own wheel transforms (the template's origin is the hub centre on the wheel's
    outer face), through the body's placement: x the tyre's mid-plane (outer face less half the tyre
    width: FM4's rule, the R8's front 0.9320 - 0.1175 = 0.8130 and its outer track), y the hub centre, z
    negated (model z = -z). track ({"front" / "rear": metres}, registry "track_m"): the maker's track,
    centre to centre - each mid-plane at half of it, FM4's outer track (faces) the mid-plane plus half
    the tyre. FM2023's wheel origin is not one point on every car: taken as the tyre's face it gives one
    car's tracks within 1.1 cm of its maker's, but the 2015 Cayman GTS's 4.0 / 2.5 cm narrow of Porsche's
    1,527 / 1,539 mm (its front tyres 2.6 cm inside the arch lips) and the NSX's rear 1.8 cm narrow;
    taken as the rim's face the Cayman fits within 0.8 cm, the NSX's front 3.2 cm wide."""
    ids = {"LF": 5, "RF": 6, "RR": 7, "LR": 8}
    out, faces = {}, {}
    for k, v in src.corners().items():
        if k not in ids or "wheel" not in v:
            continue
        x, y, z = v["wheel"][1][3][:3]
        axle = "front" if k[1] == "F" else "rear"
        w = tyres[axle]
        if track:
            mid = track[axle] / 2
            out[ids[k]] = (math.copysign(mid, x), y + src.dy, z - src.dz)
            faces[k] = mid + w / 2
            continue
        out[ids[k]] = (math.copysign(abs(x) - w / 2, x), y + src.dy, z - src.dz)
        faces[k] = abs(x)
    if len(out) != 4:
        raise ConvError(f"FM2023's wheel transforms: corners {sorted(src.corners())}")
    return out, faces


# The stance read off the built body (the audit's measure): the parts of the
# _lod0 file less the cabin and the rear wing; the paint (body / cockpit_body) and then any material on the left side
# (triangles whose mean x < -0.3 m) cut in side view at the hub's z and 0.5 / 1 cm either side; the lowest crossing
# above the hub is the arch lip (the median of the cuts, three or more needed), the tyre top the hub plus the tyre's
# radius.  An arch closed in side view by a liner gives no reading (None), and so does a "lip" more than
# STANCE_LINER_MM under the tyre's top: a liner or inner panel inside the tyre's outline, not the arch's edge (the
# Huracan Performante's rear read -89 mm, the hybrid hypercar's front -241, both closed by liners; a port's real gaps at stock
# are 2-84 mm)
STANCE_LINER_MM = -20.0
STANCE_SKIP_PARTS = {"interior", "steering_wheel", "seatl", "seatr", "a_pillar", "cagerace"}
STANCE_PAINT = ("body", "cockpit_body")
# Max lowering keeps the tyre top this far under the arch lip (ride_floor): the lip reading is the median of five cuts
# 2 cm apart, which on a lip sloping toward the tyre's front or back differs by a few millimetres from the true closest
# point; 5 mm covers that and still shows a sliver of gap at the Race springs' minimum.  FM4 draws the static stance
# only: bump travel in motion is not counted (FM4's own cars overlap their arches in motion too)
RIDE_FLOOR_MARGIN = 0.005
# The floor is on by default for ports allocated after it came in: offers 3101-3121 were built without it
# and keep their springs (earlier ports are kept as they are) unless their registry entry sets "ride_floor": true
RIDE_FLOOR_FROM_OFFER = 3122


def built_stance(lod0, hubs, radius):
    """{"gap_mm": {axle: tyre top to arch lip, mm, or None}, "height_mm": roof over the ground, "roof_y", "top_y"} of a
    built _lod0 file (bytes).  hubs: {"F" / "R": (y, model z)} the wheel centres (CarPartPositions, z negated);
    radius: {axle: tyre radius m}.  Pure Python (no numpy), the same reading as the audit's measure.py."""
    paint, other, top, roof = [], [], -1e9, -1e9
    zm = (hubs["F"][1] + hubs["R"][1]) / 2
    for p in carbin.Carbin.parse(lod0).model.parts:
        name = p.name.lower()
        if name in STANCE_SKIP_PARTS or name.startswith("wing"):
            continue
        pool = p.pool_lod0
        if pool.count == 0:
            continue
        fl = p.floats()
        hm = math.sqrt(sum(x * x for x in fl[6:9]))
        words = pool.stride // 2
        q = struct.unpack(">%dh" % (pool.count * words), pool.data)
        pos = []
        for i in range(0, pool.count * words, words):
            s = q[i + 3] / 32767 * hm / 32767
            pos.append((fl[0] + q[i] * s, fl[1] + q[i + 1] * s, fl[2] + q[i + 2] * s))
        for sub in p.subs:
            if sub.lod != 0:
                continue
            paint_sub = sub.material.lower() in STANCE_PAINT
            for t in strip_tris(sub.ib.indices(), 0x00FFFFFF if sub.ib.size == 4 else 0xFFFF):
                if max(t) >= pool.count:
                    continue
                a, b, c = pos[t[0]], pos[t[1]], pos[t[2]]
                ty = max(a[1], b[1], c[1])
                top = max(top, ty)
                if abs((a[2] + b[2] + c[2]) / 3 - zm) < 1.0:
                    roof = max(roof, ty)
                if (a[0] + b[0] + c[0]) / 3 < -0.3:
                    other.append((a, b, c))
                    if paint_sub:
                        paint.append((a, b, c))

    def cut(tris, z, above):
        """the lowest y above `above` where the triangles' edges cross the plane at z (None: no crossing)"""
        best = None
        for t in tris:
            for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
                za, zb = a[2], b[2]
                if (za - z) * (zb - z) <= 0 and abs(zb - za) > 1e-9:
                    y = a[1] + (z - za) / (zb - za) * (b[1] - a[1])
                    if y > above and (best is None or y < best):
                        best = y
        return best

    gaps, raw = {}, {}
    for ax in ("F", "R"):
        hy, hz = hubs[ax]
        gaps[ax] = raw[ax] = None
        for tris in (paint, other):
            near = [t for t in tris if min(t[0][2], t[1][2], t[2][2]) <= hz + 0.0101
                    and max(t[0][2], t[1][2], t[2][2]) >= hz - 0.0101]
            vals = [v for v in (cut(near, hz - 0.01 + i * 0.005 if i < 4 else hz + 0.01, hy) for i in range(5))
                    if v is not None]
            if len(vals) >= 3:
                vals.sort()
                n = len(vals)
                lip = vals[n // 2] if n % 2 else (vals[n // 2 - 1] + vals[n // 2]) / 2
                raw[ax] = round((lip - hy - radius[ax]) * 1000, 1)
                gaps[ax] = raw[ax] if raw[ax] >= STANCE_LINER_MM else None
                break
    ground = ((hubs["F"][0] - radius["F"]) + (hubs["R"][0] - radius["R"])) / 2
    return {"gap_mm": gaps, "raw_mm": raw, "height_mm": round((roof - ground) * 1000, 1), "roof_y": roof, "top_y": top}


def stock_turbo(f, rows, one, c, tb, tq, rep):
    """A stock turbo part as FM4's own stock turbo cars have one (registry physics "turbo": aspiration_type,
    table, boost_bar, optional level).  FM4's 83 stock twin-turbo rows all follow the boost in bar
    (Data_Engine.StockBoost-bar), with M = MaxScale:
      MaxScale = 1 + boost / 2, RobScale = (3 M + 1) / (4 M), MinScale = 1.025 - 0.1 M, MomentInertia = 20 M - 10,
      PowerMinScale 10, TorqueDropOff 9000 / 15000 rpm, 1.0 / 0.75 (83 of 83);
      PowerMaxScale = 160 M - 110 (71 of 83; the 2010-12 BMW N54 / N55 / S63 and Ford EcoBoost engines 65-110);
      Id = EngineID x 1000, ManufacturerID / MassDiff / WeightDistDiff / Price 0.
    Every one has a stock intercooler (83 of 83: MaxScaleScale, DragScale, WindInstabilityScale 1.0, same Id,
    the turbo's level on 71).  FM4's Sim figures are the stored curve x (MaxScale + RobScale - 1) on every
    stock turbo car (XJ220 1.2423, MP4-12C 1.4167, GT-R SpecV 1.2826: the published torque and power over
    the stored curve's peaks), so the stored curve is the real one divided by that: the torque at full boost
    is the real car's, the Sim columns stay the real curve's.  Level: the sound donor's stock turbo level
    (the ET's blowoffL<level>Level / Choice pick FM4's shared turbo sounds, audio\\cars\\Turbos\\turbos.fsb,
    by the turbo part's level), else the registry's.
    A single turbo (List_UpgradeEngineTurboSingle; the 2017 Alpine A110) follows FM4's 81 stock single-turbo rows: the
    same MaxScale and RobScale from the boost, but MinScale = 1.075 - 0.1 M and MomentInertia = 40 M - 25 (81 of 81);
    PowerMaxScale is per car (30-250; 75 the median since 2008), so the registry's power_max_scale, else the sound
    donor's stock row's; the Sim figures are the stored curve x (M + RobScale - 1) as well (70 of 81 exact, the rest
    within 2.5 %).
    A positive-displacement supercharger (List_UpgradeEngineDSC, List_Aspiration 5 'DSC'; the 2023 Lotus Emira) follows
    FM4's 29 stock DSC rows (29 of 29): ZeroRPMScale = RedlineRPMScale = M = 1 + boost / 2, RobScale = (3 M + 1) / (4 M),
    TorqueDropOff as the turbos', PartsStringID / MassDiff / WeightDistDiff / Price 0, DragScale / WindInstabilityScale 1,
    a stock intercooler (MaxScaleScale 1) with every one; the Sim figures the stored curve x (M + RobScale - 1) as for
    turbos (29 of 29 exact).  Level 1 on 26 of 29 (FM2023's sound donors carry no stock DSC row): the registry's."""
    import hzcar_db
    table = tb["table"]
    eng, dc = one["Data_Engine"], one["Data_Car"]
    m = 1 + tb["boost_bar"] / 2
    rob = (3 * m + 1) / (4 * m)
    gain = m + rob - 1
    single = table == "List_UpgradeEngineTurboSingle"
    dsc = table == "List_UpgradeEngineDSC"
    level = tb.get("level")
    sd = c.get("sound_donor")
    if level is None and sd:
        got = f.execute(f"SELECT t.Level FROM [{table}] t JOIN List_UpgradeEngine u ON u.EngineID=t.EngineID AND "
                        f"u.IsStock=1 JOIN Data_Car c ON c.Id=u.Ordinal WHERE c.MediaName=? AND t.IsStock=1",
                        (sd,)).fetchone()
        level = got[0] if got else None
    if level is None:
        raise ConvError(f"physics turbo: no level (the sound donor {sd} has no stock {table} row)")
    eid = eng["EngineID"]
    pmax = 160 * m - 110
    if dsc:
        charger = {"PartsStringID": 0, "DragScale": 1.0, "WindInstabilityScale": 1.0, "ZeroRPMScale": round(m, 6),
                   "RedlineRPMScale": round(m, 6), "RobScale": round(rob, 6), "TorqueDropOffRPM0": 9000.0,
                   "TorqueDropOffRPM1": 15000.0, "TorqueDropOffScale0": 1.0, "TorqueDropOffScale1": 0.75}
    elif single:
        pmax = tb.get("power_max_scale")
        if pmax is None and sd:
            got = f.execute(f"SELECT t.PowerMaxScale FROM [{table}] t JOIN List_UpgradeEngine u ON u.EngineID=t.EngineID "
                            f"AND u.IsStock=1 JOIN Data_Car c ON c.Id=u.Ordinal WHERE c.MediaName=? AND t.IsStock=1",
                            (sd,)).fetchone()
            pmax = got[0] if got else None
        if pmax is None:
            raise ConvError("physics turbo: a single turbo needs power_max_scale (or a sound donor with a stock one)")
    if not dsc:
        charger = {"MomentInertia": round((40 * m - 25) if single else (20 * m - 10), 4), "MaxScale": round(m, 6),
                   "PowerMaxScale": round(pmax, 4),
                   "MinScale": round((1.075 if single else 1.025) - 0.1 * m, 6), "PowerMinScale": 10.0, "RobScale": round(rob, 6),
                   "TorqueDropOffRPM0": 9000.0, "TorqueDropOffRPM1": 15000.0, "TorqueDropOffScale0": 1.0,
                   "TorqueDropOffScale1": 0.75}
    parts = {table: charger,
             "List_UpgradeEngineIntercooler": {"PartsStringID": 0, "DragScale": 1.0, "WindInstabilityScale": 1.0,
                                               "MaxScaleScale": 1.0}}
    replaced = []
    for t, vals in parts.items():
        if rows.get(t):
            # a donor with a stock charger of its own (an FM4 turbo car): its one stock row (renumbered
            # with the car) gives way to the port's, written the same way as for a naturally aspirated donor
            if len(rows[t]) != 1 or not rows[t][0].get("IsStock"):
                raise ConvError(f"physics turbo: {t} has {len(rows[t])} rows, not the donor's one stock row")
            replaced.append(t)
        r = OrderedDict((col, None) for col in hzcar_db.columns(f, t))
        r.update({"Id": eid * 1000, "EngineID": eid, "Level": level, "IsStock": 1, "ManufacturerID": 0, "MassDiff": 0.0,
                  "WeightDistDiff": 0.0, "Price": 0})
        r.update(vals)
        if set(r) != set(hzcar_db.columns(f, t)):
            raise ConvError(f"physics turbo: {t} columns {sorted(set(r) ^ set(hzcar_db.columns(f, t)))}")
        if hzcar_db.fm4_row_by_pk(f, t, "Id", r["Id"]) is not None:
            raise ConvError(f"physics turbo: {t} Id {r['Id']} is another FM4 row")
        rows[t] = [r]
    dc["AspirationTypeId"] = eng["AspirationID_Stock"] = tb["aspiration_type"]
    eng["StockBoost-bar"] = tb["boost_bar"]
    full = tq["TorqueScale"]
    tq["TorqueScale"] = round(full / gain, 4)
    key = "upgrade categories with no stock part (left out)"
    if key in rep:
        rep[key] = [t for t in rep[key] if t not in parts]
    rep["turbo"] = (f"stock {table} level {level} + intercooler (Id {eid * 1000}): {tb['boost_bar']} bar, "
                    + (f"Zero / RedlineRPMScale {m:.4f}, RobScale {rob:.6f}" if dsc else
                       f"MaxScale {m:.4f}, RobScale {rob:.6f}, PowerMaxScale {pmax:.1f}") +
                    f"; AspirationTypeId {tb['aspiration_type']}; "
                    f"stored curve {full} / {gain:.6f} = {tq['TorqueScale']} N m (x the boost = {full} N m)"
                    + (f"; in place of the donor's stock {', '.join(replaced)}" if replaced else ""))


CHARGER_TABLES = ("List_UpgradeEngineTurboSingle", "List_UpgradeEngineTurboTwin", "List_UpgradeEngineTurboQuad",
                  "List_UpgradeEngineDSC", "List_UpgradeEngineCSC", "List_UpgradeEngineIntercooler")


def natural_aspiration(rows, one, rep):
    """A naturally aspirated port on a donor with a stock charger (registry physics "naturally_aspirated": a twin-turbo
    FM4 car's body and chassis under a naturally aspirated engine): the donor's charger and
    intercooler rows go, the car and engine read Natural (List_Aspiration 1) with no boost. The torque block is
    the real engine's curve as stored (no boost factor); the upgrade shop's engine rows come from the registry's
    engine_template, as for any port."""
    gone = []
    for t in CHARGER_TABLES:
        if rows.get(t):
            gone.append(f"{t} {len(rows[t])}")
            rows[t] = []
    eng, dc = one["Data_Engine"], one["Data_Car"]
    dc["AspirationTypeId"] = eng["AspirationID_Stock"] = 1
    eng["StockBoost-bar"] = 0.0
    rep["aspiration"] = ("naturally aspirated (List_Aspiration 1, no boost)"
                         + (f"; the donor's charger rows left out: {', '.join(gone)}" if gone else ""))


# Data_Car's tyre and rim figures (the dealer card) against the stock rows FM4 draws and simulates the tyres from
# (fm4-car-porting-rules "Physics, wheels"): the wheel's World x-scale is the current List_UpgradeCarBodyTireWidth* row's
# width, the rim-size morph the current List_UpgradeRimSize* row's inches
CARD_TYRE_ROWS = (("FrontTireWidthMM", "List_UpgradeCarBodyTireWidthFront", "FrontTireWidth"),
                  ("RearTireWidthMM", "List_UpgradeCarBodyTireWidthRear", "RearTireWidth"),
                  ("FrontWheelDiameterIN", "List_UpgradeRimSizeFront", "FrontWheelDiameter"),
                  ("RearWheelDiameterIN", "List_UpgradeRimSizeRear", "RearWheelDiameter"))


def card_tyres_match_rows(one, media):
    """Stop when the registry's Data_Car tyre width or rim size differs from the stock tyre-width / rim-size row: a
    port's card said 185/80 R14 while its rows stayed its donor's 165 mm / 15 in, so FM4 drew and ran 167 mm tyres on
    15-inch rims."""
    bad = []
    for card, t, col in CARD_TYRE_ROWS:
        if card in one.get("Data_Car", {}) and t in one and col in one[t] and one["Data_Car"][card] != one[t][col]:
            bad.append(f"Data_Car {card} {one['Data_Car'][card]} but the stock {t} {col} {one[t][col]}")
    if bad:
        raise ConvError(f"{media}: the dealer card's tyres differ from the rows FM4 draws and simulates them from: "
                        + "; ".join(bad) + " (set the registry physics' " + ", ".join(sorted({t for _, t, _ in CARD_TYRE_ROWS}))
                        + " to the car's own sizes, or the card to the rows')")


def apply_physics(f, rows, c, corners, faces, donor_id, rep):
    """The registry's physics block over the stock rows clone_rows made from the donor (each named table has
    exactly one row left: stock parts only)."""
    ph = c.get("physics")
    if not ph:
        return
    done = []
    one = {}
    for t in rows:
        if rows[t] and len(rows[t]) == 1:
            one[t] = rows[t][0]
    for t, cols in ph.items():
        if not t.startswith(("Data_", "List_")):
            continue
        if t not in one:
            raise ConvError(f"physics: {t} has {len(rows.get(t, []))} rows, not one stock row")
        for k, v in cols.items():
            if k not in one[t]:
                raise ConvError(f"physics: {t} has no column {k}")
            one[t][k] = v
        done.append(f"{t} {len(cols)}")
    _nine_gears(c, one, rep)
    card_tyres_match_rows(one, c["media"])
    dc, eng, cam = one["Data_Car"], one["Data_Engine"], one["List_UpgradeEngineCamshaft"]
    names = ("CurbWeight", "WeightDistribution", "SimPeakPower", "SimPeakTorque", "TopSpeed-mph", "BodyAeroLongitudinalDrag")
    old = dict(zip(names, f.execute(f"SELECT {', '.join(f'[{n}]' for n in names)} FROM Data_Car WHERE Id=?",
                                    (donor_id,)).fetchone()))
    # the engine sound: FM4 reads <Data_Engine.MediaName>_ET.xml [I: the 5 FM4 cars whose stock engine has
    # another MediaName have only that name's ET file]; the car's own ET (the sound donor's, build()) needs it
    eng["MediaName"] = c["media"]
    # torque curve: one engine with the system's torque (FM4's hybrid motor rows, Data_Motor, hold the Prius /
    # CR-Z / CT200h / Volt crank motor: battery and motor behaviour unknown, not used).  No "torque" block: the
    # donor's own curve stays, with its Sim columns, clutch and start rpm (a donor with the same engine, whose
    # curve is within a percent or so of the maker's published figures)
    t = ph.get("torque")
    if t is None:
        rep["torque curve"] = "the donor's (no registry torque block)"
        if ph.get("turbo"):
            raise ConvError("physics: a turbo block needs a torque block (the stored curve is divided by the boost)")
    else:
        _torque_rows(f, rows, ph, t, one, dc, eng, cam, old, c, rep)
    # body drag (the NSX's drag coefficient is not published): at top speed power = k v^3, so the donor's
    # drag x (P / P_donor) x (v_donor / v)^3 - Acura's 573 hp / 191 mph against FM4's own R8 figures (its
    # sheet 198 mph, its curve's 391.4 kW); the drag then stands to the real car as the donor's does
    # drag_from_top_speed "donor_top_speed_mph": the donor's own maker figure, where FM4's sheet is not one.  FM4 puts its
    # Lamborghinis 7-13 % over the maker's figures (the Superleggera '07 212.8 mph against Lamborghini's 315 km/h, the
    # LP570-4 216.7 against 202, the Aventador 233.4 against 217); against the sheet the port's drag held it at the real
    # figure while its FM4 peers run over theirs (a mid-engined port on that donor: drag 247.2, Speed rating 8.31)
    dt = ph.get("drag_from_top_speed")
    if dt:
        vd = dt.get("donor_top_speed_mph", old["TopSpeed-mph"])
        k = (dt["power_kw"] * 10 / old["SimPeakPower"]) * (vd / dt["top_speed_mph"]) ** 3
        dc["BodyAeroLongitudinalDrag"] = round(old["BodyAeroLongitudinalDrag"] * k, 4)
        rep["body drag"] = (f"{old['BodyAeroLongitudinalDrag']} x {k:.4f} = {dc['BodyAeroLongitudinalDrag']} "
                            f"({dt['power_kw']} kW / {dt['top_speed_mph']} mph against the donor's "
                            f"{old['SimPeakPower'] / 10:.1f} kW / {vd} mph"
                            + ("" if vd == old["TopSpeed-mph"] else f", the maker's (FM4's sheet {old['TopSpeed-mph']})")
                            + f"); GameDragScale {dc['GameDragScale']} kept")
    _chassis_rows(f, rows, ph, one, dc, old, corners, faces, rep, c.get("track_m"))
    rep["physics rows set"] = ", ".join(done)


def _nine_gears(c, one, rep):
    """Registry "nine_gears" {"ratio9": r}: a ninth forward gear (FM4ever's
    game code, fm4\\src\\game\\nine_gears.cpp).  FM4's gearbox row holds reverse and eight forward ratios (GearRatio0-8);
    a row with NumGears 10 is read by the game code as nine forward gears, its ninth ratio carried in the row's own
    CVTShiftTime (a non-CVT gearbox's -1.0, unused by the game for it).  The physics block's GearRatio1-8 stay the
    first eight; Data_Car.NumGears (the forward count the car's pages show) becomes 9.  Without the key nothing
    changes."""
    ng = c.get("nine_gears")
    if not ng:
        return
    r9 = ng.get("ratio9")
    tr = one.get("List_UpgradeDrivetrainTransmission")
    if tr is None:
        raise ConvError("nine_gears: no stock List_UpgradeDrivetrainTransmission row")
    if not isinstance(r9, (int, float)) or not 0.1 <= r9 <= 6.0:
        raise ConvError(f"nine_gears: ratio9 {r9!r} is not a gear ratio (0.1-6)")
    r8 = tr.get("GearRatio8")
    if not isinstance(r8, (int, float)) or r8 <= r9:
        raise ConvError(f"nine_gears: ratio9 {r9} must be below the eighth ({r8})")
    tr["NumGears"] = 10
    tr["CVTShiftTime"] = float(r9)
    one["Data_Car"]["NumGears"] = 9
    rep["nine gears"] = (f"NumGears 10, ninth {r9} in CVTShiftTime (eighth {r8}); Data_Car.NumGears 9; "
                         "the race gearbox upgrade keeps FM4's six-speed")


def _torque_rows(f, rows, ph, t, one, dc, eng, cam, old, c, rep):
    """The registry's torque block onto the stock camshaft's curve, the Sim columns, the dyno graph's axes,
    the clutch and the start rpm (apply_physics)."""
    redline = cam["RedlineRPM"]
    curve, shape = torque_curve(f, t, redline)
    tq = [r for r in rows["List_TorqueCurve"] if r["TorqueCurveID"] == cam["TorqueCurveFullThrottleID"]]
    if len(tq) != 1:
        raise ConvError("physics: the stock camshaft's torque curve row is not in the rows")
    tq = tq[0]
    last = tq[f"v{int(tq['NumTorqueValues']) - 1}"]          # FM4's value at the curve's last rpm (-2.63)
    n = len(curve)
    for i in range(186):
        tq[f"v{i}"] = round(curve[i][1] / t["system_nm"], 7) if i < n - 1 else (last if i == n - 1 else 0.0)
    tq["TorqueScale"], tq["NumTorqueValues"] = t["system_nm"], n
    tq["ZeroThrottleTorqueScale"] = t["zero_throttle_nm"]
    if ph.get("turbo"):
        stock_turbo(f, rows, one, c, ph["turbo"], tq, rep)
    elif ph.get("naturally_aspirated"):
        natural_aspiration(rows, one, rep)
    cam["TorqueCurveMaxRPM"], cam["NumRPMEntriesArray"] = float(t["max_rpm"]), n
    cam["StartRPM"] = round(ph["start_rpm_per_redline"] * redline, 2)
    # the dealership's Sim columns from the curve (the donor's: peak power x 10 = W / 100, torque N m / 100,
    # angular velocities in rad/s, GameTorqueScale not applied - the R8's 566.3 N m x 691.2 rad/s = 391.4 kW)
    within = [(r, v) for r, v in curve if r <= redline]
    rp, vp = max(within, key=lambda q: round(q[1] * q[0], 3))
    rt, vt = max(within, key=lambda q: round(q[1], 6))
    kw = vp * rp * math.pi / 30 / 1000
    dc["SimPeakPower"], dc["SimPeakAngVel"] = round(kw * 10, 6), round(rp * math.pi / 30, 6)
    dc["SimPeakTorque"], dc["SimPeakTorqueAngVel"] = round(vt / 100, 6), round(rt * math.pi / 30, 6)
    dc["SimRedlineAngVel"] = round(redline * math.pi / 30, 6)
    # the dyno graph's axes: the donor's headroom over its own peaks
    eng["EngineGraphingMaxTorque"] = round(eng["EngineGraphingMaxTorque"] * vt / (old["SimPeakTorque"] * 100), 4)
    eng["EngineGraphingMaxPower"] = round(eng["EngineGraphingMaxPower"] * kw * 10 / old["SimPeakPower"], 4)
    one["List_UpgradeDrivetrainClutch"]["ClutchMaxTorque"] = round(ph["clutch_torque_per_peak"] * t["system_nm"], 3)
    rep["torque curve"] = (f"{t['system_nm']} N m peak from {rt:.0f} rpm, {kw:.1f} kW ({kw / 0.7457:.0f} hp) at "
                           f"{rp:.0f} rpm, redline {redline:.0f}, {n} values to {t['max_rpm']} rpm; below "
                           f"{t['engine_nm_rpm'][0]} rpm {shape[0]}'s shape (its peak {shape[1]:.0f} rpm)")


def _chassis_rows(f, rows, ph, one, dc, old, corners, faces, rep, track=None):
    """Springs, dampers, bars, differential, ride heights and the body's wheel figures (apply_physics)."""
    # springs, dampers and anti-roll bars: the donor's ride frequencies and damping ratios at the NSX's axle
    # loads (rate and damping x axle mass; the NSX's own are not published)
    m0, m1 = old["CurbWeight"] * 100, dc["CurbWeight"] * 100
    kf = (m1 * dc["WeightDistribution"]) / (m0 * old["WeightDistribution"])
    kr = (m1 * (1 - dc["WeightDistribution"])) / (m0 * (1 - old["WeightDistribution"]))
    # ride heights: tyre radius less the wheel centre's height (FM4's rule: radius - PartPosY = stock ride
    # height, 390 of 679 FM4 cars within 3 mm over both axles, the R8 within 0.4 mm)
    radius = {"front": dc["FrontWheelDiameterIN"] * 0.0127 + dc["FrontTireWidthMM"] / 1000 * dc["FrontTireAspect"] / 100,
              "rear": dc["RearWheelDiameterIN"] * 0.0127 + dc["RearTireWidthMM"] / 1000 * dc["RearTireAspect"] / 100}
    y = {"front": (corners[5][1] + corners[6][1]) / 2, "rear": (corners[7][1] + corners[8][1]) / 2}
    # FM4 measures the ride height from the ground up to the body's Data_CarBody.BottomCenterWheelbasePosy,
    # not to the model's origin: the wheels are drawn at ground + radius with the ground at that height less
    # the ride height. The R8 (the NSX's donor) has it at 0; FM4's Cayman R '12 at +0.078, and the 2015
    # Cayman GTS on it, with the ride height taken from the origin, sat 7.8 cm low, its wheels drawn that far
    # up in the arches (F10 frame-42705: the front wheels at body-space y 0.346 / 0.355, the data's 0.269)
    bottom_y = one["Data_CarBody"]["BottomCenterWheelbasePosy"] or 0.0
    rh = {a: round(radius[a] - y[a] + bottom_y, 4) for a in radius}
    model_rh = {a: round(radius[a] - y[a], 4) for a in radius}
    sd = one["List_UpgradeSpringDamper"]
    for axle, sid, k in (("front", sd["FrontSpringDamperPhysicsID"], kf), ("rear", sd["RearSpringDamperPhysicsID"], kr)):
        r = next(x for x in rows["List_SpringDamperPhysics"] if x["SpringDamperPhysicsID"] == sid)
        for col in ("SpringRate", "DampenBumpRate", "DampenReboundRate"):
            for pre in ("Def", "Min", "Max"):
                r[pre + col] = round(r[pre + col] * k, 4)
        d = rh[axle] - r["DefRideHeight"]
        r["MaxCompressHeight"] = round(r["MaxCompressHeight"] * rh[axle] / r["DefRideHeight"], 4)
        for pre in ("Def", "Min", "Max"):
            r[pre + "RideHeight"] = round(r[pre + "RideHeight"] + d, 4)
    bar = {}
    for axle, table, k in (("front", "List_UpgradeAntiSwayFront", kf), ("rear", "List_UpgradeAntiSwayRear", kr)):
        r = next(x for x in rows["List_AntiSwayPhysics"] if x["AntiSwayPhysicsID"] == one[table]["AntiSwayPhysicsID"])
        for pre in ("Def", "Min", "Max"):
            r[pre + "SwaybarStiffness"] = round(r[pre + "SwaybarStiffness"] * k, 4)
        bar[axle] = r
    # anti-roll bars from the real bar sizes (registry "anti_roll_bars_mm": outer diameter, wall): a tube's
    # torsional stiffness goes with OD^4 - ID^4, so the bars set the front : rear split; the level stays the
    # donor's (its two bars' sum after the axle-load scaling above).  Lever arms and motion ratios are not
    # published: both axles are taken alike.
    ab = ph.get("anti_roll_bars_mm")
    if ab:
        j = {a: ab[a][0] ** 4 - (ab[a][0] - 2 * ab[a][1]) ** 4 for a in ("front", "rear")}
        total = bar["front"]["DefSwaybarStiffness"] + bar["rear"]["DefSwaybarStiffness"]
        was = {a: bar[a]["DefSwaybarStiffness"] for a in bar}
        for a in ("front", "rear"):
            s = total * j[a] / (j["front"] + j["rear"]) / bar[a]["DefSwaybarStiffness"]
            for pre in ("Def", "Min", "Max"):
                bar[a][pre + "SwaybarStiffness"] = round(bar[a][pre + "SwaybarStiffness"] * s, 4)
        rep["anti-roll bars"] = (f"front : rear {j['front'] / j['rear']:.4f} from the tubes ({ab['front'][0]} x "
                                 f"{ab['front'][1]} / {ab['rear'][0]} x {ab['rear'][1]} mm, OD^4 - ID^4); the "
                                 f"axle-load-scaled sum {total:.4f} kept: front {was['front']} -> "
                                 f"{bar['front']['DefSwaybarStiffness']}, rear {was['rear']} -> "
                                 f"{bar['rear']['DefSwaybarStiffness']}")
    # the rear differential from the real torque-bias ratios (registry "differential"): FM4's stock values are
    # tiers (rear accel 0, 250, 400 ... 1450; front = rear / 2 on all 679 stock rows; decel 0, 1/8, 1/4 or 1/2
    # of accel).  The accel tier from FM4's cars with published lock: Cayman R 22 % -> 400, 997 GT3 / GT3 RS
    # 28 % -> 850, 911 GT2 RS 28 % -> 1000; a TBR's lock fraction is (TBR - 1) / (TBR + 1).  Decel and accel
    # are one quantity (the upgrade diffs: 1142 / 285.6, 1500 / 750), so decel = accel x coast lock / drive
    # lock keeps the real car's coast : drive ratio whatever FM4's absolute scale is (no FM4 stock row has
    # decel above accel: the 997 GT3's 40 % coast is 106.25).  FM4 has no preload column.
    dl = ph.get("differential")
    if dl:
        d = one["List_UpgradeDrivetrainDifferential"]
        lock = {k: (dl[k] - 1) / (dl[k] + 1) for k in ("rear_drive_tbr", "rear_coast_tbr")}
        was = (d["RearLimitedSlipTorqueAccel"], d["RearLimitedSlipTorqueDecel"])
        d["RearLimitedSlipTorqueAccel"] = float(dl["rear_accel_fm4"])
        d["RearLimitedSlipTorqueDecel"] = round(dl["rear_accel_fm4"] * lock["rear_coast_tbr"] / lock["rear_drive_tbr"], 4)
        rep["differential"] = (f"rear accel / decel {was[0]} / {was[1]} -> {d['RearLimitedSlipTorqueAccel']} / "
                               f"{d['RearLimitedSlipTorqueDecel']} (TBR {dl['rear_drive_tbr']} / {dl['rear_coast_tbr']}: "
                               f"lock {lock['rear_drive_tbr']:.3f} / {lock['rear_coast_tbr']:.3f}); front "
                               f"{d['FrontLimitedSlipTorqueAccel']}, centre {d['CenterLimitedSlipTorqueAccel']}, "
                               f"rear split {d['RearToqueSplit']}")
    dc["FrontStockRideHeight"], dc["RearStockRideHeight"] = rh["front"], rh["rear"]
    cb = one["Data_CarBody"]
    cb["ModelWheelbase"] = round((corners[5][2] + corners[6][2]) / 2 - (corners[7][2] + corners[8][2]) / 2, 6)
    cb["ModelFrontTrackOuter"] = round(faces["LF"] + faces["RF"], 6)
    cb["ModelRearTrackOuter"] = round(faces["LR"] + faces["RR"], 6)
    # FM4 adds a car's CarTrackOffsets to each wheel's place (sub_824D6418): a donor's row is FM4's tuning for the donor's
    # own model (one donor's -0.015 m front and rear held the port's tyres 1.5 cm further inside the arch lips than the
    # maker's track puts them).  With the maker's track (registry track_m) the offsets are 0, as on the donors without a row
    if track:
        for r in rows.get("CarTrackOffsets") or []:
            was = tuple(r[k] for k in ("FrontOffset", "RearOffset", "UpgradeFrontOffset", "UpgradeRearOffset"))
            if any(was):
                for k in ("FrontOffset", "RearOffset", "UpgradeFrontOffset", "UpgradeRearOffset"):
                    r[k] = 0.0
                rep["track offsets"] = f"the donor's CarTrackOffsets {was} -> 0 (the maker's track, registry track_m)"
    # the model's own ride heights stay tyre radius less wheel centre (FM4's Cayman R: 0.0594 against its 0.0546 /
    # 0.0651, its springs at 0.1504 / 0.1424 over its +0.078 reference; the R8 the same three)
    cb["ModelFrontStockRideHeight"], cb["ModelRearStockRideHeight"] = model_rh["front"], model_rh["rear"]
    cb["BottomCenterWheelbasePosZ"] = round(-((corners[5][2] + corners[7][2]) / 2), 6)
    rep["springs, dampers, anti-roll bars"] = f"the donor's x {kf:.4f} front, x {kr:.4f} rear (axle loads)"
    rep["ride heights"] = (f"front {rh['front']} rear {rh['rear']} (tyre radius {radius['front']:.4f} / "
                           f"{radius['rear']:.4f} less wheel centre {y['front']:.4f} / {y['rear']:.4f}" +
                           (f", plus the body's ride-height reference BottomCenterWheelbasePosy {bottom_y:+.4f}; the "
                            f"model's {model_rh['front']} / {model_rh['rear']})" if bottom_y else ")"))


# The car's own factory paints (registry "colours": "fm2023"). FM2023's ManufacturerColors.bin is a Grub
# bundle with one LCNM chunk: u8 count, per paint u8 1, u32 0x1d, three floats (the menu swatch: the base
# colour in sRGB), u8 length + the paint's material path (CarPaint_Calibrated\<name>.materialbin, the shared
# library) [V: the 2015 Cayman GTS's 15]. In the material, car_automotive_paint's 0xC0CB2820 is the base
# colour (linear; its sRGB is the swatch), 0x38B56360 the second colour and 0x604BA06B their mix (PAINT_MIX).
# FM4's Combo_Colors (Sequence, Metallic, RGB 0xRRGGBB, ColorClassId) against FM2023's paints on 217 cars
# both games have (the nearest-hue colour of the same car): solid paints FM4 = 1.2 x the base (linear; median
# error 0.019), metallic ones the base without a gain - FM4's metallic shader adds the sparkle. The list is
# FM2023's, not always the real car's palette (the 2016 NSX's 4 paints are other makes' materials).
PAINT_BASE, PAINT_FLAKE, PAINT_MIX = 0xC0CB2820, 0x38B56360, 0x604BA06B
PAINT_SOLID_GAIN, PAINT_FLAKE_SHARE = 1.2, 0.05


PAINT_LIBRARY = "Game:\\Media\\cars\\_library\\materials\\_FMNext\\"


# A factory matte (registry colours_extra "matte": true): FM4 has no matte finish in its colour
# tables, its own matte colours are per-colour shader settings, colorshadersettings<Sequence>.xml,
# on a colour flagged Metallic [V: LAM_Reventon_08's colour 1, LAM_SestoElemento_11's,
# MAS_GranTurismoS_10's 6, 11, 17: Metallic 1, FresnelScalar 0, the broad highlights
# SpecularAmount2 / 3]. FresnelScalar is the sharp reflection of the environment: on the 2021 AMG
# ONE's red, not flagged Metallic, 0 was "almost too matte" and 0.2 "too glossy", "the reflections
# are way too sharp, not diffuse like you would see in a satin paint". PaintScale the Reventon's,
# the highlights the GranTurismo's colour 6 (powers 12 / 2) with its amounts 8 / 8 raised to 12 /
# 12, and a neutral MetalColor / MetalScale, its 0.4 raised to 0.55 (without them "patagonia still
# needs whiter highlights"). <cockpit_body> too: in the cockpit view FM4 draws the bonnet with that
MATTE_COLOUR_SETTINGS = """<ShaderSettings>
  <body>
    <PaintScale value="0.750000"/>
    <SpecularAmount2 value="12.000000"/>
    <SpecularPower2 value="12.000000"/>
    <SpecularAmount3 value="12.000000"/>
    <SpecularPower3 value="2.000000"/>
    <FresnelScalar value="0.000000"/>
    <MetalColor r="0.550000" g="0.550000" b="0.550000"/>
    <MetalScale value="1.000000"/>
  </body>
  <cockpit_body>
    <FresnelScalar value="0.000000"/>
    <SpecularAmount value="0.000000"/>
    <SpecularCubeScalar value="0.000000"/>
    <SpecularAmount2 value="0.000000"/>
  </cockpit_body>
</ShaderSettings>
"""


def paint_rgb(lib, path):
    """((r, g, b), metallic) of an FM2023 library paint (a full Game:\\ path), converted as the factory paints are."""
    params = lib.base(path)[1]
    base = params.get(PAINT_BASE, (None, None))[1]
    if base is None:
        return None
    flake = params.get(PAINT_FLAKE, (None, None))[1] or base
    name = path.rsplit("\\", 1)[-1].lower()
    metallic = any(w in name for w in ("_met", "metallic", "pearl", "crystal"))
    w = params.get(PAINT_MIX, (None, PAINT_FLAKE_SHARE))[1]
    w = w if isinstance(w, float) else PAINT_FLAKE_SHARE
    lin_ = [((1 - w) * base[i] + w * flake[i]) * (1.0 if metallic else PAINT_SOLID_GAIN) for i in range(3)]
    return tuple(min(255, max(0, round(_srgb(min(1.0, v))))) for v in lin_), metallic


def factory_colours(zp, lib, car_id, rows, f, rep, extra=(), own=True, own_rgb=None, stripe=None, schemes=None,
                    first=None, drop=(), swatches=None):
    """rows["Combo_Colors"] replaced by the FM2023 car's own factory paints (see PAINT_BASE); the donor's two-tone
    exceptions dropped.  Metallic: the paint's name says so (_met, metallic, pearl, crystal).  ColorClassId: FM4's
    nearest List_ColorClass colour (the colour filter's groups).  Returns the Sequence of each matte colour.
    schemes (registry stripe_schemes): each paint scheme's livery slot (channel STRIPE_SLOT_CHANNEL) as the stripe
    colour - a scheme with stripes becomes two factory colours, striped then plain - see STRIPE_SCHEMES.
    swatches: a list given gets one dict per colour, in Sequence order (its paint's material name, colour, stripe and
    registry name: the paint names' input, paint_words.car_names)."""
    from fzip import FZip
    z = FZip(zp)
    info = next((i for i in z.infos() if i.filename.lower() == "manufacturercolors.bin"), None)
    data = z.read(info) if info else None
    z.close()
    if data is None:
        raise ConvError("registry colours fm2023: the car zip has no ManufacturerColors.bin")
    o = data.index(b"LCNM")
    off, size = struct.unpack_from("<II", data, o + 12)
    c = data[off:off + size]
    classes = [(cid, ((ui >> 16) & 255, (ui >> 8) & 255, ui & 255)) for cid, name, ui in
               f.execute("SELECT ColorClassId, ColorClass, UIColor FROM List_ColorClass") if name != "Odd"]
    template = dict(rows["Combo_Colors"][0])
    if SOURCE_FIRST and "BaseTexture" in template:
        # SOURCE_FIRST: the car's own body texture on every colour (a colour's own sheet below where a key names one); the
        # donor's first row is only the columns' template, and 7 of FM4's 503 cars give colour 1 a texture of their own
        # (nodamage_black.tga, ...), which a port does not ship
        template["BaseTexture"] = "nodamage.tga"
    # registry stripe_schemes "channel": the scheme slot that holds the stripe paint (default STRIPE_SLOT_CHANNEL, the livery
    # slot 0x2): e.g. accent strips in carPaint_secondary, ManufacturerColors.bin's secondary slot 0xf00
    # (its silver scheme's burnt orange; the green schemes repeat the body paint there, the carbon schemes a carbon)
    slot_channel = STRIPE_SLOT_CHANNEL
    if schemes and schemes.get("channel") is not None:
        ch_ = schemes["channel"]
        slot_channel = int(ch_, 0) if isinstance(ch_, str) else int(ch_)
    paths, stripes, p = [], [], 1
    for k in range(c[0]):
        # u8 slots, then per slot u32 channel, three floats, u8 length + path: one slot a paint on every earlier car;
        # the 2021 AMG ONE's one paint has five (the body's Patagonia red matte, then its secondary paint, livery
        # sticker and two carbons, channels 0x1d / 0xf00 / 0x2 / 0xf000 / 0x100000) - the body's (the first) is the paint
        q = p + 1
        stripes.append(None)
        for s in range(c[p]):
            ln = c[q + 16]
            path_ = c[q + 17:q + 17 + ln].decode("latin-1")
            if s == 0:
                paths.append(path_)
            elif struct.unpack_from("<I", c, q)[0] == slot_channel and "nodraw" not in path_.lower():
                stripes[-1] = path_
            q += 17 + ln
        p = q
    # registry "colours_first": one of the car's own paints (its material name) offered first - FM4's colour 1, the colour
    # of the car-select picture and of a newly bought car; its stripe slot moves with it.  Unset,
    # the file's order
    if first:
        own_names = [re.split(r"[\\/]", pth)[-1].lower().removesuffix(".materialbin") for pth in paths]
        if first.lower() not in own_names:
            raise ConvError(f"registry colours_first {first!r}: not among the car's own paints ({', '.join(own_names)})")
        i = own_names.index(first.lower())
        paths.insert(0, paths.pop(i))
        stripes.insert(0, stripes.pop(i))
    # registry "colours_drop": paints of the car's own list (material names) left out - a source game's list holding
    # colours the real car was not offered in; unset, all kept
    if drop:
        own_names = [re.split(r"[\\/]", pth)[-1].lower().removesuffix(".materialbin") for pth in paths]
        unknown = {d.lower() for d in drop} - set(own_names)
        if unknown:
            raise ConvError(f"registry colours_drop {sorted(unknown)}: not among the car's own paints ({', '.join(own_names)})")
        keep = [k for k, n in enumerate(own_names) if n not in {d.lower() for d in drop}]
        paths, stripes = [paths[k] for k in keep], [stripes[k] for k in keep]
    # registry "colours_extra": more of FM2023's library paints after the car's own
    # (the 2021 AMG ONE's list holds one), each "<folder>\<name>" under _FMNext
    # (CarPaint_Calibrated\abyssblack_met_mcl), chosen as FM2023 does for its
    # Mercedes cars: the nearest other make's paint registry "colours_own": false
    # leaves the car's own list out (the AMG ONE's one paint is a matte, Patagonia
    # red Magno, which FM4's factory colours, solid or metallic, cannot show)
    if not own:
        paths = []
    own_count = len(paths)
    # (a library with its own prefix, an FM7 media folder's: "carcolors\<name>" under its base materials)
    paths += [getattr(lib, "paint_library", PAINT_LIBRARY) + e["paint"] + ".materialbin" for e in extra]
    out, names, matte, stripe_of, plain_of, entry_of = [], [], [], [], [], []
    for pi, path in enumerate(paths):
        params = lib.base(path)[1]
        base = params.get(PAINT_BASE, (None, None))[1]
        if base is None:
            continue
        flake = params.get(PAINT_FLAKE, (None, None))[1] or base
        name = path.rsplit("\\", 1)[-1][:-len(".materialbin")]
        metallic = any(w in name.lower() for w in ("_met", "metallic", "pearl", "crystal"))
        # the mix of the two colours (0x604BA06B): 0.9 on the GTS's night blue, sapphire blue and rhodium silver,
        # whose second colour is the paint's real one (night blue's base is brown, its second a dark blue; rhodium's
        # base light blue, its second a neutral silver); near 0 on guards red (0.09), graphite (0.013), mahogany
        # (0.02), where the base is the colour
        w = params.get(PAINT_MIX, (None, PAINT_FLAKE_SHARE))[1]
        w = w if isinstance(w, float) else PAINT_FLAKE_SHARE
        lin_ = [((1 - w) * base[i] + w * flake[i]) * (1.0 if metallic else PAINT_SOLID_GAIN) for i in range(3)]
        rgb = tuple(min(255, max(0, round(_srgb(min(1.0, v))))) for v in lin_)
        if pi >= own_count and extra[pi - own_count].get("rgb"):
            rgb = tuple(extra[pi - own_count]["rgb"])      # registry: the player's colour over the paint's
        # registry "colour_rgb" {paint name: [r, g, b]}: a colour of the car's own list over the converted one - a paint
        # whose two colours are complementary (a grey of a light blue base and a dark olive second colour, mix 0.795)
        # comes out tinted from the linear mix, where FM2023's menu swatch is neutral
        if pi < own_count and name.lower() in (own_rgb or {}):
            rgb = tuple(own_rgb[name.lower()])
        cls = min(classes, key=lambda q: sum((rgb[i] - q[1][i]) ** 2 for i in range(3)))[0]
        # a matte in the car's own list by its name (`<name>_matt_<make>`, as the materials of FM2023's matte factory
        # paints are named; every earlier car's own list had none)
        is_matte = (bool(extra[pi - own_count].get("matte")) if pi >= own_count else
                    "_matt" in name.lower())
        # registry stripe_schemes: a scheme whose livery slot holds a paint is offered striped (first, as FM2023 shows it)
        # and plain; every other colour plain.  A plain colour's stripe is its own paint (the stripe meshes then vanish
        # into the body, as FM2023's NoDraw slot hides them)
        variants = [None]
        # stripe_schemes "same_paint_plain": a scheme whose stripe slot repeats its body paint is a plain colour (its strips
        # vanish into the body, as FM2023 draws them; FM4's plain body texture, no outline round them)
        same_paint = bool(schemes and schemes.get("same_paint_plain") and pi < own_count and stripes[pi]
                          and stripes[pi].lower() == path.lower())
        if schemes and pi < own_count and stripes[pi] and not same_paint:
            got = paint_rgb(lib, stripes[pi])
            sname = stripes[pi].rsplit("\\", 1)[-1][:-len(".materialbin")].lower()
            # stripe_schemes "rgb" {paint: [r, g, b]}: a flop paint (a black base turning to a bright second colour, mixed
            # low: Porsche's agate grey) reads far darker by the linear mix than FM2023 shows it (as colour_rgb)
            if got is not None and sname in {k.lower() for k in schemes.get("rgb", {})}:
                got = (tuple({k.lower(): v for k, v in schemes["rgb"].items()}[sname]), got[1])
            if got is not None:
                variants = [(got, stripes[pi].rsplit("\\", 1)[-1][:-len(".materialbin")]), None]
                # stripe_schemes "plain": false - the striped colour alone, without its plain twin
                if schemes.get("plain", True) is False:
                    variants = variants[:1]
        elif schemes and pi >= own_count and extra[pi - own_count].get("stripe"):
            # colours_extra "stripe" on a stripe_schemes car: a colour the source has no scheme for, striped in its own
            # stripe colour (FM4's value) on the same stripe meshes; unset, such a colour stays plain as before
            e_ = extra[pi - own_count]
            variants = [((tuple(int(v) for v in e_["stripe"][:3]), bool(e_.get("stripe_metallic"))), "own stripe")]
        for var in variants:
            r = dict(template)
            r.update({"ID": car_id * 1000 + len(out) + 1, "Ordinal": car_id, "Sequence": len(out) + 1,
                      "Metallic": int(metallic or is_matte), "RGB": (rgb[0] << 16) | (rgb[1] << 8) | rgb[2],
                      "ColorClassId": cls})
            out.append(r)
            entry_of.append(extra[pi - own_count] if pi >= own_count else None)
            stripe_of.append(var[0] if var else None)
            plain_of.append(None if var else (rgb, bool(metallic)))
            if schemes and not var and STRIPE_PLAIN_TEXTURE:
                r["BaseTexture"] = STRIPE_PLAIN_TEXTURE
            if entry_of[-1] is not None and entry_of[-1].get("band_texture"):
                # registry colours_extra "band_texture" + "band_rgb": this colour's own body texture, the outside sheet
                # with the side band's black cell in band_rgb (build_models, PAINT_BAND_SHEETS), as FM4's own cars give a
                # colour its own sheet (the 1980 5 Turbo's nodamageblue, the 1973 XB Falcon's nodamage_silver)
                r["BaseTexture"] = entry_of[-1]["band_texture"] + ".tga"
            if entry_of[-1] is not None and entry_of[-1].get("decal_texture"):
                # registry colours_extra "decal_texture": this colour's own body texture, its badges from decal_pictures
                # in decal_rgb (build_models, DECAL_RECOLOUR_SHEETS)
                r["BaseTexture"] = entry_of[-1]["decal_texture"] + ".tga"
            if entry_of[-1] is not None and entry_of[-1].get("carbon_texture"):
                # registry colours_extra "carbon_texture": this colour's own body texture, the paint in bare carbon
                # (build_models, CARBON_SHEETS, carbon_body_sheet)
                r["BaseTexture"] = entry_of[-1]["carbon_texture"] + ".tga"
            if is_matte:
                matte.append(len(out))
            names.append(f"{name} {rgb[0]:02X}{rgb[1]:02X}{rgb[2]:02X}{' met' if metallic else ''}"
                         f"{' matte' if is_matte else ''}"
                         f"{' + stripes ' + var[1] + ' %02X%02X%02X' % var[0][0] if var else ''}")
            e_ = entry_of[-1]
            if e_ is not None and e_.get("stripe"):
                # registry colours_extra "stripe" (the per-colour stripes below) and "name" (the maker's paint name)
                names[-1] += " + stripe %02X%02X%02X" % tuple(e_["stripe"][:3])
            if e_ is not None and e_.get("band_texture"):
                names[-1] += f" + band {e_['band_texture']}"
            if e_ is not None and e_.get("carbon_texture"):
                names[-1] += f" + carbon {e_['carbon_texture']}"
            if e_ is not None and e_.get("name"):
                names[-1] = f"{r['Sequence']} \"{e_['name']}\" {names[-1]}"










    if not out:
        raise ConvError("registry colours fm2023: no paint with a base colour in ManufacturerColors.bin")
    rows["Combo_Colors"] = out
    rows.pop("Combo_Colors_Exceptions", None)
    rep["paint colours"] = f"FM2023's own {len(out)} (ManufacturerColors.bin): " + ", ".join(names)
    if stripe:
        # registry "stripe_paint": the second colour on every factory colour, as FM4's own two-tone cars store it (the
        # Veyron 16.4 '09: Combo_Colors_Exceptions HasStripe 1, ColorStripe 0xRRGGBB per Sequence, laid by the livery render
        # where the body texture's alpha is set; no FM4 car uses HasColor2)
        rgb = stripe_rgb(lib, stripe)
        rows["Combo_Colors_Exceptions"] = [
            OrderedDict([("ID", car_id * 1000 + 900 + k), ("Ordinal", car_id), ("Sequence", r["Sequence"]), ("HasColor2", 0),
                         ("Color2", 0), ("HasStripe", 1), ("ColorStripe", (rgb[0] << 16) | (rgb[1] << 8) | rgb[2])])
            for k, r in enumerate(out)]
        # the stripe tint itself: StripeColors (Ordinal, Sequence, ColorStripe, MetallicAmount), which the livery render lays
        # where the body texture's alpha is set (g_CarStripeColor).  The donor's rows came along with the car (the
        # Veyron 16.4's dark red 0x870000 on colour 1, metallic: the W16 hypercar's accents, its nose badge and engine-cover lettering
        # drew red); replaced, one a factory colour, the paint solid or metallic as its name says
        rows["StripeColors"] = [OrderedDict([("Ordinal", car_id), ("Sequence", r["Sequence"]),
                                             ("ColorStripe", (rgb[0] << 16) | (rgb[1] << 8) | rgb[2]),
                                             ("MetallicAmount", 1.0 if any(k in stripe["paint"].lower() for k in
                                                                           ("_met", "metallic", "pearl")) else 0.0)])
                                for r in out]
        rep["stripe colour"] = (f"{stripe['paint']} {rgb[0]:02X}{rgb[1]:02X}{rgb[2]:02X} on the paint, an opaque cell "
                                f"({', '.join(sorted(STRIPE_MATERIALS))}), every factory colour")
    elif schemes:
        # registry stripe_schemes: each factory colour its own stripe (StripeColors and the two-tone exception,
        # as for stripe_paint above): the scheme's livery paint on a striped colour, the body's own paint on a
        # plain one (the paint shop's live change, the stripes' tint is laid by the livery render, so the stripes
        # sit on the livery layout, STRIPE_LIVERY; a swatch cell outside it kept the loaded colour's tint)
        def rgb24(t):
            return (t[0] << 16) | (t[1] << 8) | t[2]
        # The striped colours carry the stripe exception (the paint shop's swatch shows the stripe colour
        # as a line, as FM4's own striped cars); the plain ones their body texture without the stripes
        # (STRIPE_PLAIN_TEXTURE, swapped live). Every colour has a StripeColors tint, the plain ones their
        # own body colour (and metallic): the tint follows the paint shop's cursor at once and the texture
        # a few updates later, so in between the stripes show in the body colour, not the sheet's grey
        striped = [(r, s) for r, s in zip(out, stripe_of) if s]
        rows["Combo_Colors_Exceptions"] = [
            OrderedDict([("ID", car_id * 1000 + 900 + k), ("Ordinal", car_id), ("Sequence", r["Sequence"]), ("HasColor2", 0),
                         ("Color2", 0), ("HasStripe", 1), ("ColorStripe", rgb24(s[0]))])
            for k, (r, s) in enumerate(striped)]
        # A bare-carbon colour (colours_extra carbon_texture: its own body texture, the paint's layout and the strips drawn in
        # carbon) has no StripeColors row: without one FM4 keeps the texture's own texels (stripe_fix.cpp, sub_82415D80); a
        # tint would lay one flat colour over its weave
        rows["StripeColors"] = [OrderedDict([("Ordinal", car_id), ("Sequence", r["Sequence"]),
                                             ("ColorStripe", rgb24((s or p)[0])), ("MetallicAmount", 1.0 if (s or p)[1] else 0.0)])
                                for r, s, p, e in zip(out, stripe_of, plain_of, entry_of)
                                if not (e is not None and e.get("carbon_texture"))]
        rep["stripe colour"] = (f"per paint scheme (registry stripe_schemes; {', '.join(sorted(STRIPE_MATERIALS))} on an opaque "
                                f"cell): " + ", ".join(f"{r['Sequence']} {s[0][0]:02X}{s[0][1]:02X}{s[0][2]:02X}" if s else
                                                        f"{r['Sequence']} plain (its own colour"
                                                        f"{', ' + STRIPE_PLAIN_TEXTURE if STRIPE_PLAIN_TEXTURE else ''})"
                                                        for r, s in zip(out, stripe_of)))
    elif any(e.get("stripe") for e in extra):
        # registry colours_extra "stripe": [r, g, b] - each factory colour its own stripe colour (FM4's value: a solid paint
        # converted as the factory paints, PAINT_SOLID_GAIN), as FM4's 2010 Shelby GT500 stores one white with three stripe
        # colours: StripeColors tints the sheet's opaque texels (registry paint_stripes) and Combo_Colors_Exceptions
        # (HasStripe, ColorStripe) draws the stripe line on the paint shop's swatch.  A colour with no "stripe" keeps its
        # own body colour there (its stripes vanish into the paint).  "stripe_metallic": the tint's MetallicAmount
        def rgb24(t):
            return (t[0] << 16) | (t[1] << 8) | t[2]
        striped = [(r, e) for r, e in zip(out, entry_of) if e is not None and e.get("stripe")]
        rows["Combo_Colors_Exceptions"] = [
            OrderedDict([("ID", car_id * 1000 + 900 + k), ("Ordinal", car_id), ("Sequence", r["Sequence"]), ("HasColor2", 0),
                         ("Color2", 0), ("HasStripe", 1), ("ColorStripe", rgb24(e["stripe"]))])
            for k, (r, e) in enumerate(striped)]
        rows["StripeColors"] = [
            OrderedDict([("Ordinal", car_id), ("Sequence", r["Sequence"]),
                         ("ColorStripe", rgb24(e["stripe"]) if e is not None and e.get("stripe") else r["RGB"]),
                         ("MetallicAmount", float(e.get("stripe_metallic", 0.0)) if e is not None and e.get("stripe")
                          else 1.0 if r["Metallic"] else 0.0)])
            for r, e in zip(out, entry_of)]
        rep["stripe colour"] = ("per factory colour (registry colours_extra \"stripe\"): " +
                                ", ".join(f"{r['Sequence']} %02X%02X%02X" % tuple(e["stripe"][:3]) for r, e in striped))
    return matte


def stripe_rgb(lib, stripe):
    """(r, g, b) of the registry stripe_paint's FM2023 library paint, converted as the factory paints (factory_colours)."""
    params = lib.base(PAINT_LIBRARY + stripe["paint"] + ".materialbin")[1]
    base = params.get(PAINT_BASE, (None, None))[1]
    if base is None:
        raise ConvError(f"registry stripe_paint: {stripe['paint']} has no base colour")
    flake = params.get(PAINT_FLAKE, (None, None))[1] or base
    w = params.get(PAINT_MIX, (None, PAINT_FLAKE_SHARE))[1]
    w = w if isinstance(w, float) else PAINT_FLAKE_SHARE
    metallic = any(k in stripe["paint"].lower() for k in ("_met", "metallic", "pearl", "crystal"))
    lin_ = [((1 - w) * base[i] + w * flake[i]) * (1.0 if metallic else PAINT_SOLID_GAIN) for i in range(3)]
    return tuple(min(255, max(0, round(_srgb(min(1.0, v))))) for v in lin_)


def dc_spec(col, c, f, donor_id):
    """A Data_Car value as built: the registry's physics block, else the donor's."""
    v = (c.get("physics") or {}).get("Data_Car", {}).get(col)
    return v if v is not None else f.execute(f"SELECT [{col}] FROM Data_Car WHERE Id=?", (donor_id,)).fetchone()[0]


def sound_tuning(f, c, donor, rep):
    """{"ET": bytes, "CMT": bytes}: the engine and car-model audio tuning of the registry's sound_donor (else the
    physics donor), the ET's EngineSettings set from sound_et.  The intake / exhaust sounds are chosen per
    upgrade level of the car's intake / exhaust part (the XJ220's stock parts are level 2, its ET names sounds
    from L2 only; the NSX's stock parts are the donor's level 1): every level takes the sound donor's stock
    level's files, so the stock sound plays whatever level the car's part has.  Every sound bank the harmonic
    tunings name must be on FM4's disc 1 (or disc 2's install packs), or in the downloaded pack of a sound donor
    from one (with its HT files)."""
    from fzip import FZip
    sd = c.get("sound_donor") or donor
    et = model3car.audio_tuning(sd, "ET").decode("latin-1")
    cmt = model3car.audio_tuning(sd, "CMT")
    for k, v in (c.get("sound_et") or {}).items():
        et, n = re.subn(rf'(<EngineSettings\b[^>]*\b{k}=")[^"]*(")', rf"\g<1>{v}\g<2>", et)
        if n != 1:
            raise ConvError(f"{sd}_ET.xml: no EngineSettings {k}")
    if sd != donor:
        cid = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sd,)).fetchone()[0]
        for block, table in (("EngineIntake", "List_UpgradeEngineIntake"), ("Exhaust", "List_UpgradeEngineExhaust")):
            lvl = f.execute(f"SELECT t.Level FROM [{table}] t JOIN List_UpgradeEngine u ON u.EngineID=t.EngineID AND "
                            f"u.IsStock=1 WHERE u.Ordinal=? AND t.IsStock=1", (cid,)).fetchone()[0]
            m = re.search(rf"<{block}>\s*<Upgrade ([^/]*)/>", et)
            levels = dict(re.findall(r'(L\d)="([^"]*)"', m.group(1)))
            stock = levels[f"L{lvl}"]
            et = et[:m.start(1)] + " ".join(f'{k}="{stock}"' for k in levels) + et[m.end(1):]
            rep[f"sound {block}"] = f"{stock} at every level ({sd}'s stock part is level {lvl})"
    # the banks: HT file -> <Soundbank name> in disc 1's soundbanks\lod1 or disc 2's car packs (offers 1-4,
    # installed with the game; the XJ220 is a disc-2 car: 6T0_300ZX_EngAmb and 6T2_911T_Int are in its pack,
    # offer 1), <Wavebank name> in soundbanks\burbles.  Disc 2's banks from the dev build's index of FM4's packs
    # (hzbatch.Banks, frozen_figures.json fm4 / banks / packs).
    import hzcar_db
    eng = DATA / "extracted" / "disc1" / "media" / "audio" / "cars" / "Engines"
    lod1 = {p.name.lower() for p in (eng / "soundbanks" / "lod1").glob("*.fsb")}
    packs = hzcar_db._frozen().get("fm4", {}).get("banks", {}).get("packs", {})
    lod1 |= {b for b, labels in packs.items()
             if any(re.search(r"\(offer [1-4]\)$", lab) for lab in labels)}
    burbles = {p.name.lower() for p in (eng / "soundbanks" / "burbles").glob("*.fsb")}
    ht = FZip(eng / "harmonictuning.zip")
    names = {i.filename.split("/")[-1].lower(): i for i in ht.infos()}
    # A sound donor from a downloaded pack (an FM4 car of the Porsche Expansion Pack): its HT files and banks sit in
    # that pack, which the car then needs installed as it needs a donor from it (build_inventory: every FM4 car the
    # registry entry names); FM4 mounts an installed pack's media for every car, as the Horizon ports' pack banks
    # (fm4_bank_needs). Read only for an HT disc 1 lacks: a sound donor of disc 1 or disc 2 is unchanged.
    sd_pack, sd_hts = None, {}
    banks, missing = [], []
    for h in sorted(set(re.findall(r'"([^"]+_HT\.xml)"', et))):
        if h.lower() not in names:
            if sd_pack is None:
                got = model3car.fm4_pack_zip(sd)
                sd_pack = {}
                if got is not None:
                    pz, close, rec = got
                    sd_hts = {i.filename.split("/")[-1].lower(): pz.read(i) for i in pz.infos()
                              if "/harmonictuning/" in i.filename.lower() and i.filename.lower().endswith(".xml")}
                    close()
                    sd_pack = rec
            data = sd_hts.get(h.lower())
            if data is None:
                missing.append(h)
                continue
            for b in re.findall(rb'<Soundbank name="([^"]+)"', data):
                banks.append(b.decode())
                labels = packs.get(b.decode().lower()) or packs.get(f"{b.decode().lower()}.fsb") or []
                if b.decode().lower() not in lod1 and f"{b.decode().lower()}.fsb" not in lod1 and \
                        not any(lab.endswith(f"(offer {sd_pack.get('offer')})") for lab in labels):
                    missing.append(b.decode())
            for w in re.findall(rb'<Wavebank name="([^"]+)"', data):
                if w.decode().lower() not in burbles and f"{w.decode().lower()}.fsb" not in burbles:
                    missing.append(w.decode())
            rep["sound pack"] = f"{sd}'s HT files and banks from {sd_pack.get('display')} (offer {sd_pack.get('offer')})"
            continue
        data = ht.read(names[h.lower()])
        for b in re.findall(rb'<Soundbank name="([^"]+)"', data):
            banks.append(b.decode())
            if b.decode().lower() not in lod1 and f"{b.decode().lower()}.fsb" not in lod1:
                missing.append(b.decode())
        for w in re.findall(rb'<Wavebank name="([^"]+)"', data):
            if w.decode().lower() not in burbles and f"{w.decode().lower()}.fsb" not in burbles:
                missing.append(w.decode())
    ht.close()
    if missing:
        raise ConvError(f"{sd}'s engine sound names files FM4's disc 1 lacks: {missing}")
    rep["engine sound"] = f"{sd}'s ET / CMT ({', '.join(sorted(set(banks)))}); " + \
        ", ".join(f"{k} {v}" for k, v in (c.get("sound_et") or {}).items())
    return {"ET": et.encode("latin-1"), "CMT": cmt}


SOUND_FALLBACK = "SOUND_FALLBACK"      # the log line of a car whose FM2023 sound could not be made (hzbatch.py)


def fm2023_engine_sound(c, args, stage, out_root, rep):
    """The car's own FM2023 engine sound in place of the sound donor's (registry "fm2023_sound": {"bank":
    the FM2023 FMOD bank, "use": true only once the car's sound is approved}): fm23sound.py
    builds PCM16 banks, HT files and the ET's sound blocks from the bank's event graph, with the sound donor's ET
    (already in the stage) as the template.  The ET is replaced in the stage, the HT files join it
    (media/audio/cars/Engines/HarmonicTuning, as hzcar's), and the banks go to the package's loose folder
    (Media/audio/cars/Engines/Soundbanks/LOD1 and Soundbanks/burbles, where FM4 streams them from).  Returns
    [(path under <offer>_pri_65, bytes)].  An FM7 car's "fm2023_sound" names its FM7 bank (the same key: the car's
    own newer-Forza sound)."""
    import fm23sound
    from fzip import FZip
    snd = c["fm2023_sound"]
    media = c["media"]
    et_path = stage / "media" / "audio" / "cars" / "Engines" / "EngineTuning" / f"{media}_ET.xml"
    et = et_path.read_text(encoding="latin-1")
    es = dict(re.findall(r'(\w+)="([^"]*)"', re.search(r"<EngineSettings [^>]*/>", et).group(0)))
    idle = float(snd.get("idle", es["audio_rpm_idle"]))
    redline = float(snd.get("redline", es["audio_rpm_redline"]))
    work = out_root / "fm2023_sound"
    work.mkdir(parents=True, exist_ok=True)
    # the exhaust HT of the first level that has one (a donor whose stock parts are level 2 names "NA.xml" at 0 / 1)
    exh = next(n for n in re.findall(r'L\d="([^"]+)"', re.search(r"<Exhaust>\s*<Upgrade [^>]*>", et).group(0))
               if n.lower() != "na.xml")
    ht = FZip(DATA / "extracted" / "disc1" / "media" / "audio" / "cars" / "Engines" / "harmonictuning.zip")
    donor_ht = work / exh
    donor_ht.write_bytes(ht.read(next(i for i in ht.infos() if i.filename.split("/")[-1].lower() == exh.lower())))
    ht.close()
    out = work / "out"
    # a car from an FM7 `media` folder (registry "game": "fm7") takes its own FM7 bank the same way: one
    # `.bank` per car under the folder --fm7 names, FADPCM and FM7's event format (fm23sound.Fev7)
    fm7 = c.get("game") == "fm7"
    game_name = "FM7" if fm7 else "FM2023"
    try:
        model = fm23sound.build_car(snd["bank"], media, idle, redline, et_path, donor_ht, out, work / "cache",
                                    args.fm7 if fm7 else args.fm2023, float(snd.get("gain", 1.0)),
                                    log=lambda *a: None, overrun_mix=snd.get("overrun", "all"),
                                    volume_adjustments=snd.get("volume_adjustments"),
                                    game="fm7" if fm7 else "fm2023")
    except AssertionError:
        raise                           # FM4_SOUND_CHECK: the C and the Python differ (a fault to fix, not a fallback)
    except Exception as e:              # noqa: BLE001 - any fault: the car keeps its sound donor's sound
        # FM4ever Setup counts the car (hzbatch.py build_newer reads SOUND_FALLBACK from this log)
        why = f"{type(e).__name__}: {e}"
        rep["engine sound"] = rep.get("engine sound", "the sound donor's") + \
            f"; {game_name}'s own ({snd['bank']}) could not be made, so the donor's stays: {why}"
        print(f"{SOUND_FALLBACK} {media}: {why}", flush=True)
        return []
    et_path.write_bytes((out / "et" / f"{media}_ET.xml").read_bytes())
    for p in sorted((out / "ht").glob("*.xml")):
        dst = stage / "media" / "audio" / "cars" / "Engines" / "HarmonicTuning" / p.name
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(p.read_bytes())
    loose = [(f"Media/audio/cars/Engines/Soundbanks/LOD1/{p.name}", p.read_bytes()) for p in sorted((out / "banks").glob("*.fsb"))]
    loose += [(f"Media/audio/cars/Engines/Soundbanks/burbles/{p.name}", p.read_bytes())
              for p in sorted((out / "banks" / "burbles").glob("*.fsb"))]
    rep["engine sound"] = (f"{game_name}'s own ({snd['bank']}): " + "; ".join(
        f"{m['fm4_group']} {len(m['points'])} loops" for m in model["slots"].values())
        + (", the overrun set in the intake slot" if model["overrun_slot"] else "")
        + f"; {sum(len(d) for _, d in loose) / 1e6:.1f} MB of banks")
    return loose


def build(args):
    import hzcar_db
    from fzip import write_zip, check_layout, CAR_PACKAGE_DEFLATE
    global DAMAGE_SCALE, BADGE_MAX_DENSITY, REVERSE_LIGHTS, UNLIT_LAMP_CHANNELS, LIT_TAIL_GLASS, STRIPE_MATERIALS, STRIPE_RGBA
    global STRIPE_LIVERY, DIAL_FACES, PAINT_STRIPES, PAINT_BAND_POINT_MATERIALS, PAINT_BAND_BLACK, STRIPE_BADGES_CUT
    global PAINT_BAND_SHEETS, DECAL_RECOLOUR_SHEETS, BADGE_MAX_SIDE, BRAKE_INK_BOX, STRIPE_OVERLAYS, CARBON_SHEETS
    global LIVERY_EXACT, DECAL_PART_DENSITY, BADGE_TEXTURE_DENSITY, TILE_PATTERNS, DECAL_UV_LIMIT, FH5_WHEEL_DETAIL, FH5_REVERSE_CHANNEL
    global KITS_KEEP_STOCK, STRIPE_STICKERS_CUT, STRIPE_OFF_SHARED, SOURCE_FIRST, SOURCE_LIB
    reg = load_registry()
    c = entry_of(reg, args.media)
    # registry "source_first": true / false over the default (from offer SOURCE_FIRST_FROM_OFFER on)
    SOURCE_FIRST = bool(c.get("source_first", (c.get("offer") or 0) >= SOURCE_FIRST_FROM_OFFER))
    SOURCE_SHADER_BLOCKS.clear()
    SOURCE_SHADER_JOIN.clear()
    KITS_KEEP_STOCK = c.get("kits_keep_stock_layout") or False
    if KITS_KEEP_STOCK is not True and not isinstance(KITS_KEEP_STOCK, (bool, list)):
        raise SystemExit(f"{c['media']}: registry kits_keep_stock_layout is true or a list of FM4 kit part names")
    # registry "game": "fm7" - a car from an FM7 `media` folder (fm7src.py): --fm7 names the folder holding it, never a default;
    # "fh5" - a car from a Forza Horizon 5 folder (imported only then): --fh5.  --source picks another game's
    # zip of the same car for a candidate build (FH5's NSX against FM2023's)
    game = getattr(args, "source", None) or c.get("game")
    fm7 = game == "fm7"
    fh5 = game == "fh5"
    if fh5:
        import fh5src
        if not getattr(args, "fh5", None):
            raise SystemExit(f"{c['media']}: an FH5 car needs --fh5 (the folder holding Forza Horizon 5's media folder)")
        if not fh5src.is_install(args.fh5):
            raise SystemExit(f"--fh5 {args.fh5}: no FH5 car library there (media\\Cars\\_library\\Materials.zip ...)")
    if fm7 and not getattr(args, "fm7", None):
        raise SystemExit(f"{c['media']}: an FM7 car needs --fm7 (the folder holding the FM7 media folder)")
    if fm7 and not fm7src.is_media_folder(args.fm7):
        raise SystemExit(f"--fm7 {args.fm7}: no FM7 car library there (media\\base\\cars\\_library\\materials.zip ...)")
    if not args.fm2023 and not fm7 and not fh5:
        if os.environ.get("FM4_DATA"):
            raise SystemExit("no --fm2023: FM4ever Setup names the Forza Motorsport (2023) folder it found")
        if DEFAULT_FM2023 is None:
            raise SystemExit("no --fm2023: name the Forza Motorsport (2023) folder (or set FM4_FM2023)")
        args.fm2023 = str(DEFAULT_FM2023)
    if getattr(args, "fm4_store", None):
        model3car.FM4_STORE = args.fm4_store
    if _newer_native():
        # the C library is there (FM4ever Setup): xds's tiling and block decoding in it too (track_native, setup\native\
        # fm4track.c), the same bytes as xds's Python
        xds.use_native(True)
    DAMAGE_SCALE = float(c.get("damage_scale", DAMAGE_SCALE))
    BADGE_MAX_DENSITY = float(c.get("badge_density", BADGE_MAX_DENSITY))
    DECAL_PART_DENSITY = {k: float(v) for k, v in (c.get("decal_density") or {}).items()}
    BADGE_TEXTURE_DENSITY = {k.lower(): float(v) for k, v in (c.get("badge_texture_density") or {}).items()}
    TILE_PATTERNS = bool(c.get("tile_patterns"))
    DIAL_FACES = c.get("dial_faces") or None
    DECAL_UV_LIMIT = float(c.get("decal_uv_limit", DECAL_UV_LIMIT))
    REVERSE_LIGHTS = bool(c.get("reverse_lights", REVERSE_LIGHTS))
    UNLIT_LAMP_CHANNELS = frozenset(int(v) for v in c.get("unlit_lamp_channels", ()))
    LIT_TAIL_GLASS = bool(c.get("lit_tail_glass"))
    # an FH5 car by default: FH5's lowest LODs carry paint triangles whose livery UVs span the sheet (the NSX's
    # bumperR_a_LOD5: one from (0.87, 0.88) to (0.24, 0.08)), whose bounding boxes filled the room for the cells
    LIVERY_EXACT = bool(c.get("livery_exact_area", game == "fh5"))
    FH5_WHEEL_DETAIL = game == "fh5"
    FH5_REVERSE_CHANNEL = game == "fh5"
    STRIPE_LIVERY = bool(c.get("stripe_schemes"))
    STRIPE_OFF_SHARED = bool((c.get("stripe_schemes") or {}).get("off_shared"))
    STRIPE_MATERIALS = frozenset(m.lower() for m in (c.get("stripe_paint") or c.get("stripe_schemes") or {})
                                 .get("materials", ()))
    PAINT_STRIPES = c.get("paint_stripes") or None
    STRIPE_BADGES_CUT = bool(c.get("stripe_badges_cut", bool(c.get("stripe_schemes") or c.get("stripe_paint"))
                                   and (c.get("offer") or 0) >= STRIPE_BADGES_FROM_OFFER))
    STRIPE_STICKERS_CUT = bool(c.get("stripe_stickers_cut"))
    PAINT_BAND_POINT_MATERIALS, PAINT_BAND_BLACK = frozenset(), None
    PAINT_BAND_SHEETS = {e["band_texture"]: tuple(e["band_rgb"]) for e in c.get("colours_extra") or () if e.get("band_texture")}
    DECAL_RECOLOUR_SHEETS = {e["decal_texture"]: (tuple(e["decal_rgb"]), {s.lower() for s in e["decal_pictures"]})
                             for e in c.get("colours_extra") or () if e.get("decal_texture") and not e.get("decal_hide")}
    # colours_extra "decal_hide": true - the decal_pictures left out on that colour (no
    # decal_rgb); its sheet without the stripes when the colour is plain on a stripe_schemes
    # car (no "stripe": its BaseTexture is this sheet, not STRIPE_PLAIN_TEXTURE): a solid
    # added colour with neither the factory stripes nor the door script
    DECAL_RECOLOUR_SHEETS.update({e["decal_texture"]: (None, {s.lower() for s in e["decal_pictures"]}, True,
                                                       bool(c.get("stripe_schemes")) and not e.get("stripe"),
                                                       tuple(e["decal_rgb"]) if e.get("decal_rgb_pictures") else None,
                                                       {s.lower() for s in e.get("decal_rgb_pictures") or ()})
                                  for e in c.get("colours_extra") or () if e.get("decal_texture") and e.get("decal_hide")})
    CARBON_SHEETS = {e["carbon_texture"]: e for e in c.get("colours_extra") or () if e.get("carbon_texture")}
    BADGE_MAX_SIDE = int(c.get("badge_max_side", DECAL_MAX_SIDE))
    BRAKE_INK_BOX = bool(c.get("brake_ink_box"))
    STRIPE_OVERLAYS = (c.get("stripe_schemes") or {}).get("overlays", True) is not False
    if PAINT_BAND_SHEETS and (c.get("paint_band") or {}).get("black_material", "black_glass") == "black_glass":
        raise SystemExit(f"{c['media']}: registry colours_extra band_texture recolours paint_band's black cell, which "
                         "black_glass never shows: paint_band black_material \"badge\"")
    if c.get("paint_band") and not PAINT_STRIPES:
        raise SystemExit(f"{c['media']}: registry paint_band takes its lettering's colour from paint_stripes' \"point\"")
    for k in ("car_id", "offer", "offer_id", "package", "mapping_id", "string_names"):
        if not c.get(k):
            raise SystemExit(f"{c['media']}: not allocated (fm23car.py allocate --write)")
    media, car_id = c["media"], c["car_id"]
    # model3car.py's allocator does not read this registry: an arcade car allocated after this one can take
    # the same id / package (the Hornet took 1413 / 4d53091048000585 from the NSX)
    for a in json.loads((HERE / "arcade_cars.json").read_text(encoding="utf-8"))["cars"]:
        for k in ("car_id", "package", "offer", "mapping_id"):
            if a.get(k) is not None and a.get(k) == c.get(k):
                raise SystemExit(f"{media}: {k} {c[k]} is also the arcade car {a['media']}'s "
                                 f"(clear this car's ids in {REGISTRY.name} and run fm23car.py allocate --write)")
    if fh5:
        # media\Cars\<source>.zip, the name matched without regard to case (registry "source_fh5" when FH5's differs)
        zp = fh5src.car_zip(args.fh5, c.get("source_fh5") or c["source"])
        if zp is None:
            raise SystemExit(f"no media\\Cars\\{c.get('source_fh5') or c['source']}.zip in {args.fh5} (--fh5)")
    else:
        zp = Path(args.fm7 if fm7 else args.fm2023) / "media" / "pcfamily" / "cars" / f"{c['source']}.zip"
    if not zp.is_file():
        raise SystemExit(f"no {zp} (the player's " + ("FM7 media folder, --fm7)" if fm7 else
                                                      "Forza Motorsport install, --fm2023)"))

    def source_lib():
        if fh5:
            return fh5src.library_class()(args.fh5, zp)
        return fm7src.library_class()(args.fm7, zp) if fm7 else MaterialLib(args.fm2023)
    out_root = Path(args.out) / media
    stage, pack_root = out_root / "stage", out_root / "pack"
    pkg = pack_root / c["package"]
    for d in (stage, pkg):
        if d.exists():
            shutil.rmtree(d)
    rep = Counter()
    rep["source"] = str(zp)
    f = fm4_db()
    donor = c["donor"]
    donor_id = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (donor,)).fetchone()[0]
    mid_z, wheel_y, wheels = donor_axles(f, donor_id)
    lib = source_lib()
    # SOURCE_FIRST reads FM2023's own textures for the grain, grille and plastic finish (FM2023 only)
    SOURCE_LIB = lib if SOURCE_FIRST and not fm7 and not fh5 else None
    STRIPE_RGBA = (stripe_rgb(lib, c["stripe_paint"]) + (255,) if c.get("stripe_paint") else
                   STRIPE_SCHEME_CELL if c.get("stripe_schemes") else None)
    src = Source(zp, c, rep, lib)
    # SOURCE_FIRST: FM2023's own vertex normals in place of the recomputed ones (source_mesh_normals; registry
    # "source_normals" over the default; FM2023 only: the decoding is checked on FM2023's cars).  The registry's
    # angle_normals then smooths only what has none of its own
    src.source_normals = bool(c.get("source_normals", SOURCE_FIRST)) and not fm7 and not fh5
    # SOURCE_FIRST: the driver's hip from the skeleton's anchor_butt (registry "hip_from_source" over the default); registry
    # hip_offset_m still nudges it
    src.hip_from_source = bool(c.get("hip_from_source", SOURCE_FIRST))
    if fm7:
        src.reader = fm7src.Reader(src.part_map.get)
    elif fh5:
        src.reader = fh5src.Reader(src.part_map.get)
    src.place(mid_z, wheel_y)
    kit_table_text = None
    if c.get("kits_from_table"):
        # the kits decided from the source's own kit table (kits_from_table); a car without the key keeps its own block
        table_kits, kit_table_text = kits_from_table(c, zp, rep)
        c = dict(c, kits=table_kits)
    kits, up_spec = opted_blocks(c)
    not_offered = [k for k in kits.get("slots", []) if not k.get("offer", True)]
    if not_offered:
        rep["kits not offered (registry offer false)"] = "; ".join(
            f"{k['part']} ({k['slot']} L{k['level']}): {k.get('offer_why', 'no reason given')}" for k in not_offered)
    src.load(kit_file_bases(kits))
    missing_aftermarket(c, src.left_out, rep)
    if c.get("exterior_replace"):
        exterior_replace(src, c["exterior_replace"], rep)
    if c.get("paint_band"):
        add_paint_band(src, c["paint_band"], rep)
    if c.get("decal_crop"):
        decal_crop(src, c["decal_crop"], rep)
    wheel_files = build_wheel(src, lib, donor, media, rep)
    # the steering-wheel anchor and the cockpit eye: FM2023's own locators. FM4: the eye is
    # CarPartPositions PartId 9 (the steering-wheel anchor the driver's hands hold) plus
    # CameraOverrides' CamCockpitOffset, z negated; PartId 4 is the wheel mesh's own offset.
    # (A first build kept the R8's anchor-to-mesh offset: the hands sat 3.3 cm high)
    loc = src.locators()
    # the driver's seat camera: the one on the steering wheel's side (FM2023 has carLocator_seatCamLF and RF on
    # the NSX and on right-hand-drive cars; the LF one put a right-hand-drive car's eye in the passenger seat)
    seat = "carLocator_seatCam" + ("RF" if loc.get("carLocator_steeringWheel", (0,))[0] > 0 else "LF")
    if "carLocator_steeringWheel" not in loc or seat not in loc:
        raise SystemExit(f"Locators.xml has no carLocator_steeringWheel / {seat}")
    anchor, eye = loc["carLocator_steeringWheel"], loc[seat]
    rep["cockpit eye (model space)"] = f"{eye[0]:.3f} {eye[1]:.3f} {eye[2]:.3f} (FM2023's {seat})"
    # registry "eye_raise_m": FM4's cockpit eyes sit 0.19-0.21 m above
    # PartId 9 (the R8 0.21, XJ220 0.21, 2000GT 0.20, Ford GT 0.19; the
    # NSX's FM2023 camera 0.193); one FM2023 seat camera sat only 0.138
    if c.get("eye_raise_m"):
        eye = (eye[0], eye[1] + c["eye_raise_m"], eye[2])
        rep["cockpit eye (model space)"] += f", raised {c['eye_raise_m']} m (registry eye_raise_m): {eye[1]:.3f}"
    # registry "eye_forward_m": FM4's cockpit eyes sit 0.45-0.50 m behind PartId 9 (the Cayman R '12 0.45, the NSX's
    # FM2023 camera 0.50); FM2023's 2015 Cayman GTS seat camera sits inside its headrest, 0.70 m
    # behind (model space: forward is -z)
    if c.get("eye_forward_m"):
        eye = (eye[0], eye[1], eye[2] - c["eye_forward_m"])
        rep["cockpit eye (model space)"] += f", moved {c['eye_forward_m']} m forward (registry eye_forward_m): z {eye[2]:.3f}"
    rep["steering-wheel anchor (model space)"] = (f"{anchor[0]:.3f} {anchor[1]:.3f} {anchor[2]:.3f} "
                                                  f"(FM2023's carLocator_steeringWheel)")
    template = model3car.template_files(c["templates"])
    rep["template files"] = f"{c['templates']}: {template[0]}"
    dash_mode = c.get("dash", "own")
    if dash_mode not in ("own", "borrowed", "analog"):
        raise SystemExit(f"{media}: registry \"dash\" is {dash_mode!r}: \"own\" (the car's FM2023 page converted), "
                         f"\"borrowed\" ({DASH_DONOR}'s scene reskinned) or \"analog\" (needle dials: \"gauges\")")
    # analog needles with the car's own screen too (the 2015 Cayman GTS: tach and speedometer needles beside a page
    # FM2023 draws; FM4's own Cayman R '12 has both its needle records and a digital dash scene)
    gauges = c.get("gauges") if dash_mode in ("analog", "own") else None
    if dash_mode == "analog" and not gauges:
        raise SystemExit(f"{media}: registry \"dash\": \"analog\" needs \"gauges\"")
    files, geo, dz = build_models(src, template, media, eye, rep, lib, donor, own_dash=dash_mode == "own", kits=kits,
                                  gauges=gauges)
    lib.close()
    SOURCE_LIB = None
    # The hands: FM4 poses them against the anchor (PartId 9), which on FM4's own cars sits a
    # fixed way from the rim's 9 and 3 o'clock grips: 5-11 cm above (mostly about 6) and 0.5-4 cm
    # in front, on its x (18 disc cars; the R8: 5.6 cm above, 1.6 cm in front). So the anchor
    # takes the donor's place against the NSX's grips, in height and depth; x stays the locator's.
    # FM2023's locator sat at the grips' height and 2.5 cm behind them: the hands clipped through
    # the rim (twice; an earlier "too high" came with an anchor wrong in depth as well).
    d_anchor = f.execute("SELECT PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND PartId=9",
                         (donor_id,)).fetchone()
    g_donor = rim_grips(dz["cockpit"])
    g_car = rim_grips(files[f"{media.lower()}_cockpit.carbin"])
    hands_grip = g_car
    if geo.get("grips_mid"):
        # FM4's own cars: PartId 9 is the midpoint of the cockpit's two outer grips (driver_controls) on all eight
        # checked; the grips are FM2023's hand anchors on the rim
        anchor = geo["grips_mid"]
        rep["steering-wheel anchor"] = (f"{anchor[0]:+.4f} {anchor[1]:+.4f} {anchor[2]:+.4f} (model space): the "
                                        f"midpoint of the driver controls' outer grips")
    elif d_anchor and g_donor and g_car:
        y = g_car[1] + (d_anchor[0] - g_donor[1])
        z = g_car[2] + (-d_anchor[1] - g_donor[2])
        rep["steering-wheel anchor"] = (f"y {anchor[1]:+.4f} -> {y:+.4f}, model z {anchor[2]:+.4f} -> {z:+.4f} "
                                        f"(the donor's anchor {d_anchor[0] - g_donor[1]:+.4f} above and "
                                        f"{g_donor[2] + d_anchor[1]:+.4f} in front of its rim's grips)")
        anchor = (anchor[0], y, z)
    # The player's own fit from the cockpit view, on top (the registry's "hands_adjust_m": down / back, metres)
    adj = c.get("hands_adjust_m")
    if adj:
        anchor = (anchor[0], anchor[1] - adj.get("down", 0.0), anchor[2] + adj.get("back", 0.0))
        rep["steering-wheel anchor"] = rep.get("steering-wheel anchor", "") + (
            f"; then {adj.get('down', 0.0):.3f} m down and {adj.get('back', 0.0):.3f} m back (registry "
            f"hands_adjust_m): y {anchor[1]:+.4f}, model z {anchor[2]:+.4f}")
    # registry "countdown_forward_m": PartId 9 moved forward (model -z) that far, the cockpit eye kept
    # where it is (its CamCockpitOffset taken from the moved anchor). The 3-2-1 in-car cut is FM4's generic
    # 321Cams.xml, a camera at car part handsAnchor = PartId 9 + (0.008, 0.163, 0.6645 behind): on FM4's
    # 503 cars 0.15-0.24 m behind the cockpit eye (median 0.18; the Enzo 0.16). The V12 hybrid sits its eye
    # only 0.39 m behind PartId 9 and its seat back 0.14 m behind the eye, so the cut looked at the back of
    # the seat from 11 cm. The hands follow DriverHandsOffset, not PartId 9. Unset, nothing moves.
    cf = c.get("countdown_forward_m")
    if cf:
        anchor = (anchor[0], anchor[1], anchor[2] - cf)
        rep["steering-wheel anchor"] = rep.get("steering-wheel anchor", "") + (
            f"; then {cf:.3f} m forward (registry countdown_forward_m: the 3-2-1 in-car cut, the cockpit eye kept): "
            f"model z {anchor[2]:+.4f}, the cut's camera at z {anchor[2] + 0.6645:+.4f}")
    cars_dir = stage / "media" / "cars" / media
    cars_dir.mkdir(parents=True, exist_ok=True)
    if c.get("fm4_damage"):
        files = fm4_damage_dents(files, media, rep)
    for name, data in files.items():
        (cars_dir / name).write_bytes(data)
    wdir = stage / "media" / "wheels" / media
    wdir.mkdir(parents=True, exist_ok=True)
    for name, data in wheel_files.items():
        # "<media>_rightside/<file>": registry wheel_rear's model in FM4's second wheel folder, beside the wheel's own
        dst = (stage / "media" / "wheels" / name) if "/" in name else (wdir / name)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    # the donor's car attributes without its <Animations>: the R8's list its in-race wing (rootbone
    # wing_root_LOD0) and Autovista doors, played on car_skeleton_lod05.gr2, which this car does not ship;
    # loading the car in the dealership then read a missing file and crashed.
    # FM4's disc: 287 cars have neither animations nor a skeleton, 14 both.
    ca = dz["carattribs.xml"].decode("latin-1")
    if c.get("moving_parts"):
        # registry moving_parts: FM2023's rig and motions in FM4's files (fm23rig.py)
        motions = {rel.rsplit("/", 1)[-1][:-len(".gr2")]: data
                   for rel, data in modelbin.entries(str(zp), ("*.gr2",)) if rel.lower().startswith("animations/")}
        skeleton, animation, lines, events, facts = fm23rig.build(
            src.skeleton, motions, c["moving_parts"], lambda p: (p[0], p[1] + src.dy, -p[2] + src.dz))
        (cars_dir / "car_skeleton_lod05.gr2").write_bytes(skeleton)
        (cars_dir / "car_animations_lod05.gr2").write_bytes(animation)
        (cars_dir / "caranimationevents.xml").write_bytes(events)
        ca, n_anim = re.subn(r"<Animations>.*?</Animations>", lambda _: "<Animations>\n" + lines + "  </Animations>", ca,
                             flags=re.S)
        if n_anim != 1:
            raise ConvError(f"carattribs.xml: {n_anim} <Animations> blocks, expected 1")
        rep["car attributes"] = "the donor's, its <Animations> FM2023's motions (moving parts)"
        rep["moving parts"] = (f"skeleton {len(skeleton):,} bytes, animation {len(animation):,} bytes; hinges (FM4 model m "
                               "x, -z, y): " + ", ".join(f"{k} {v['hinge_m']}" for k, v in facts.items()))
    else:
        ca, n_anim = re.subn(r"\s*<Animations>.*?</Animations>", "", ca, flags=re.S)
        rep["car attributes"] = f"the donor's, its <Animations> removed ({n_anim} block)"
    # The driver's hands: carattribs DriverHandsOffset is where FM4 aims them.  On FM4's own cars it follows
    # the rim's 9 / 3 o'clock grip midpoint (physics space) as x = grip x, y = grip y - 0.399, z = 0.409 -
    # grip z (18 disc cars: y within 1.2 cm, z within 2.5 cm; the 2008 R8: -0.411 / 0.416).  The R8 V10
    # donor leaves it at 0, so the NSX's hands kept the R8's default reach: 10 cm past its nearer wheel, over
    # the rim's top (moving the anchor, PartId 9, never moved them).
    if hands_grip is not None:
        gx, gy, gz = hands_grip[0], hands_grip[1], -hands_grip[2]          # model -> physics (z negated)
        dho = (gx, gy - HANDS_DY, HANDS_DZ - gz)
        ca, n = re.subn(r'<DriverHandsOffset value\.x="[^"]*" value\.y="[^"]*" value\.z="[^"]*"',
                        f'<DriverHandsOffset value.x="{dho[0]:.6f}" value.y="{dho[1]:.6f}" value.z="{dho[2]:.6f}"',
                        ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} DriverHandsOffset elements, expected 1")
        rep["car attributes"] += f"; DriverHandsOffset {dho[0]:+.4f} {dho[1]:+.4f} {dho[2]:+.4f} (FM4's grip relation)"
    # registry "hands_offset" (set by from its offline fit): DriverHandsOffset as
    # given (model space, metres), over the grip relation above; "hands_scale": DriverHandsScale.  Unset, nothing changes.
    if c.get("hands_offset"):
        x, y, z = (float(v) for v in c["hands_offset"])
        ca, n = re.subn(r'<DriverHandsOffset value\.x="[^"]*" value\.y="[^"]*" value\.z="[^"]*"',
                        f'<DriverHandsOffset value.x="{x:.6f}" value.y="{y:.6f}" value.z="{z:.6f}"', ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} DriverHandsOffset elements, expected 1")
        rep["car attributes"] += f"; DriverHandsOffset {x:+.4f} {y:+.4f} {z:+.4f} (registry hands_offset)"
    if c.get("hands_scale") is not None:
        ca, n = re.subn(r'(<DriverHandsScale value=")[-\d.]+(")', lambda m: f'{m.group(1)}{float(c["hands_scale"]):.6f}{m.group(2)}', ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} DriverHandsScale elements, expected 1")
        rep["car attributes"] += f"; DriverHandsScale {float(c['hands_scale']):.3f} (registry hands_scale)"
    # The donor's own driver-pose tuning belongs to its cockpit: carattribs <Driver> Left / RightHandOffset, ButtOffset
    # and their LOD0 (cockpit view) variants.  The R8 (the NSX's donor) has none; a donor that lifts its hands 11 / 9
    # cm (+5 / +4 in the cockpit view) for its own wheel held a port's hands off its bigger,
    # other-side rim.  FM4's own cars: both hand offsets 0
    # on 35 of 120, medians 0-2 cm at every rim size.  So they are cleared: the hands then follow DriverHandsOffset
    # and the cockpit's grips (driver_controls), as the NSX's do.
    md = re.search(r"<Driver\b[^>]*>", ca)
    if md:
        tag = md.group(0)
        new, n_off = re.subn(r'((?:LeftHand|RightHand|Butt)Offset(?:LOD0)?\.[xyz]=")(-?[\d.]+)(")',
                             lambda m: m.group(1) + ("0.000000" if float(m.group(2)) else m.group(2)) + m.group(3), tag)
        cleared = sum(1 for a, b in zip(re.findall(r'Offset(?:LOD0)?\.[xyz]="([^"]*)"', tag),
                                        re.findall(r'Offset(?:LOD0)?\.[xyz]="([^"]*)"', new)) if a != b)
        if cleared:
            ca = ca.replace(tag, new, 1)
            rep["car attributes"] += f"; the donor's hand / seat pose offsets cleared ({cleared} values)"
        # registry "driver_pose" {"BodyScale": s, "BodyLean": l}: the third-person driver's size and lean (carattribs <Driver>;
        # FM4's own cars 0.9-1.1 and 0-0.24), for a cabin lower than the donor's (the V12 hybrid's roof 0.81 m over the
        # hip against its donor's 0.86: the donor's 1.085 driver's helmet came through the roof in the pre-race shots).  Unset,
        # the donor's, as every port before.  SOURCE_FIRST: FM4's most common pair (BodyScale 1.0 on 52 % of its cars,
        # BodyLean 0 on 75 %; FM2023 has neither) under the registry's
        pose = dict(c.get("driver_pose") or {})
        pose_how = {k: "registry driver_pose" for k in pose}
        if SOURCE_FIRST:
            for k, val in (("BodyScale", 1.0), ("BodyLean", 0.0)):
                if k not in pose:
                    pose[k], pose_how[k] = val, "FM4's most common, source first"
        for k, val in pose.items():
            if k not in ("BodyScale", "BodyLean"):
                raise ConvError(f"registry driver_pose: {k} (BodyScale, BodyLean)")
            md2 = re.search(r"<Driver\b[^>]*>", ca)
            tag2 = md2.group(0)
            new2, n2 = re.subn(rf'({k}=")(-?[\d.]+)(")', lambda m: m.group(1) + f"{float(val):.6f}" + m.group(3), tag2)
            if n2 != 1:
                raise ConvError(f"registry driver_pose: no {k} in the donor's <Driver>")
            ca = ca.replace(tag2, new2, 1)
            rep["car attributes"] += f"; driver {k} {float(val):g} ({pose_how[k]})"
    # the driver's headroom (driver_controls' measure) against FM4's own cabins, every port (a report line: no pack changes)
    if src.headroom is not None:
        md3 = re.search(r"<Driver\b[^>]*>", ca)
        sc_ = re.search(r'BodyScale="(-?[\d.]+)"', md3.group(0)) if md3 else None
        ln_ = re.search(r'BodyLean="(-?[\d.]+)"', md3.group(0)) if md3 else None
        low_ = src.headroom < HEADROOM_LOW and not (ln_ and float(ln_.group(1)) > 0)
        rep["driver headroom"] = (
            f"{'WARNING: a low cabin with an upright driver; ' if low_ else ''}the roof {src.headroom:.3f} m over the hip "
            f"(BodyScale {sc_.group(1) if sc_ else '?'}, BodyLean {ln_.group(1) if ln_ else '?'}); FM4's closed cars: 10th "
            f"percentile 0.83, median 0.93, lowest 0.686; under {HEADROOM_LOW} FM4 leans its driver (about 0.12, scale 0.96)")
    else:
        rep["driver headroom"] = "no roof over the hip (an open car, or the template's driver controls)"
    # the driver's shifting: paddles on a car with them (the registry's "paddle_shift"; FM4's
    # own cars set HasPaddleShifter on the GT-R SpecV, M6 '10, 333 SP, B09, Thunderbird; the
    # driver otherwise works a lever) the hands' spread on the rim: carattribs
    # DriverHandsSteeringWheelOverride is the weight of FM4's large-wheel steering clips against
    # its small-wheel ones (sub_828F0F88: the hands' anchors 0.140 m apart with the small clips,
    # 0.529 m with the large; 0 = the game fits them to the cockpit's grips). The donor's value
    # can leave the hands outside a port's rim; registry "hands_spread" sets it (the 2017 Alpine
    # A110: the donor's 0.57 held its hands wide and high, outside the rim; 0.42 puts them on
    # the rim near 9 and 3 o'clock). Absent: the donor's value, as every port before.
    if "hands_spread" in c:
        ca, n = re.subn(r'(<DriverHandsSteeringWheelOverride value=")[-\d.]+(")',
                        lambda m: f'{m.group(1)}{float(c["hands_spread"]):.6f}{m.group(2)}', ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} DriverHandsSteeringWheelOverride elements, expected 1")
        rep["car attributes"] += f"; DriverHandsSteeringWheelOverride {float(c['hands_spread']):.3f} (registry hands_spread)"
    if "paddle_shift" in c:
        ca, n = re.subn(r'HasPaddleShifter="\d"', f'HasPaddleShifter="{int(bool(c["paddle_shift"]))}"', ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} HasPaddleShifter attributes, expected 1")
        rep["car attributes"] += f"; HasPaddleShifter {int(bool(c['paddle_shift']))}"
    # an open car (registry "open_cockpit": the source models it without a roof): carattribs <General OpenCockpit="1">,
    # FM4's only open-car flag (its Z8, 250 GT, Cobra 427, 333 SP; fm4-car-porting-rules.md, "Open-top conversions"),
    # on a closed donor.  Their engine tunings set opencockpit 1 too: the registry's sound_et does that.  Absent: the
    # donor's flag, as every port before
    if "open_cockpit" in c:
        ca, n = re.subn(r'(<General\b[^>]*\bOpenCockpit=")\d(")', rf'\g<1>{int(bool(c["open_cockpit"]))}\g<2>', ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} General OpenCockpit attributes, expected 1")
        rep["car attributes"] += f"; OpenCockpit {int(bool(c['open_cockpit']))} (registry open_cockpit)"
    # parts that must not fall off in a crash (registry "kept_parts": partDrop names of the donor's <PartDropValues>):
    # on a car whose roof spoiler is a piece of the tailgate (the stock and kit tailgates differ along their edges,
    # so the wing parts hold some of the tailgate's own panel), the donor's wing drop would leave holes.  Absent: the
    # donor's list, as every port before
    for name in c.get("kept_parts", []):
        ca, n = re.subn(rf'\s*<partDrop partName="{re.escape(name)}" dropValue="[-\d.]+"\s*/>', "", ca)
        if n != 1:
            raise SystemExit(f"carattribs.xml: {n} partDrop entries named {name}, expected 1")
        rep["car attributes"] += f"; partDrop {name} removed (registry kept_parts)"
    # analog dials: the ticks that turn the needle's param into rpm (gauge_ticks); the donor's own ticks belong to
    # its own dial
    if gauges:
        ca = gauge_ticks(ca, gauges)
        rep["car attributes"] += "; <Gauges> " + ", ".join(
            f"{n} {len(g.get('ticks') or [])} ticks" for n, g in gauges.items())
    # the driver on the other side from the donor's (a right-hand-drive port on a left-hand-drive donor): the driver's
    # sideways seat offset mirrored (FM4 has no right-hand-drive flag: its RHD cars differ only in
    # positions, CarPartPositions PartId 9 x > 0 on 175 of 679, and DriverHandsOffset; ButtOffset.x is 0 on the
    # XJ220 / 2000GT)
    d_x = f.execute("SELECT PartPosX FROM CarPartPositions WHERE Ordinal=? AND PartId=9", (donor_id,)).fetchone()
    if d_x and d_x[0] * anchor[0] < 0:
        # FM4's "10 and 2" hand animations (Use10_2Animations 1) are rare - 7 of 311 disc cars,
        # five of them LHD - and RHD cars use the usual set on 76 of 79 (the 2000GT): a port on
        # the other side from its donor takes the usual set. The flag picks only the steering
        # animations (0-3 / 4-7, attribs+0x10C); the shift animations are loaded either way -
        # the missing left-hand shift was the body model's stale driver controls (body_controls)
        ca, n10 = re.subn(r'(<Use10_2Animations value=")1(")', r"\g<1>0\g<2>", ca)
        if n10:
            rep["car attributes"] += "; Use10_2Animations 1 -> 0 (the other side from the donor)"
        mb = re.search(r'ButtOffset\.x="(-?[\d.]+)"', ca)
        if mb and float(mb.group(1)) != 0.0:
            ca = ca[:mb.start(1)] + f"{-float(mb.group(1)):.6f}" + ca[mb.end(1):]
        rep["car attributes"] += (f"; the driver's side is the donor's mirror (anchor x {anchor[0]:+.3f}, the donor's "
                                  f"{d_x[0]:+.3f})" + (f": ButtOffset.x {mb.group(1)} mirrored"
                                                       if mb and float(mb.group(1)) else ""))
    if c.get("fm4_damage"):
        # registry fm4_damage: FM4's standard damage response (FM4_DAMAGE_CAR's DamageScalars, DamageScrape,
        # PartDropGlobalScalar and CarDebris crumbs) whatever the donor carries (the DLC donors' weak rows, the Veyron's,
        # all zeros), the donor's partDrop rows kept; the dent words are made by dentsynth (fm4_damage_dents)
        ca = fm4_damage_table(ca, FM4_DAMAGE_CAR)
        rep["car attributes"] += f"; damage response (DamageScalars, DamageScrape, PartDropGlobalScalar, CarDebris) {FM4_DAMAGE_CAR}'s"
    elif c.get("damage_table"):
        # registry damage_table: an FM4 car whose <DamageScalars> rows and <DamageScrape>
        # replace the donor's (impact speed mph -> dent radius and depth; -3). The Veyron's
        # 60 / 120 / 180 mph rows gave the W16 hypercar a tenth of a standard car's dent at
        # 40 mph; 247 of FM4's 315 disc cars use 5 / 35 / 98, the R8 V10's among them
        other = model3car.donor_files(model3car.template_files(c["damage_table"]))["carattribs.xml"].decode("latin-1")
        rows = re.findall(r"[ \t]*<DamageScalars [^>]*>\r?\n?", other)
        scrape = re.search(r"<DamageScrape [^>]*>", other)
        mine = list(re.finditer(r"[ \t]*<DamageScalars [^>]*>\r?\n?", ca))
        if len(rows) != 3 or len(mine) != 3 or not scrape or not re.search(r"<DamageScrape [^>]*>", ca):
            raise ConvError(f"registry damage_table: {c['damage_table']} or {donor} lacks three DamageScalars and a DamageScrape")
        ca = ca[:mine[0].start()] + "".join(rows) + ca[mine[-1].end():]
        ca = re.sub(r"<DamageScrape [^>]*>", lambda _: scrape.group(0), ca, count=1)
        # and its PartDropGlobalScalar, which scales every part-drop threshold: FM4's DLC tables pair their weak rows with a
        # low one (the 2015 Cayman GTS's donor 0.15), so with the standard rows alone its bumpers would fall at a touch
        glob = re.search(r"<PartDropGlobalScalar [^>]*>", other)
        if glob and re.search(r"<PartDropGlobalScalar [^>]*>", ca):
            ca = re.sub(r"<PartDropGlobalScalar [^>]*>", lambda _: glob.group(0), ca, count=1)
        rep["car attributes"] += f"; damage table (DamageScalars, DamageScrape, PartDropGlobalScalar) {c['damage_table']}'s"
    if c.get("backfire_yaw") is not None:
        # registry backfire_yaw: the flames turned from the box face FM4 picks (backfire_direction)
        ca = backfire_direction(ca, c["backfire_yaw"])
        rep["car attributes"] += f"; BackfireYaw {float(c['backfire_yaw']):.6f} (registry backfire_yaw)"
    (cars_dir / "carattribs.xml").write_bytes(ca.encode("latin-1"))
    # SOURCE_FIRST: the source's blocks (SOURCE_SHADER_BLOCKS: carbon) in place of the donor's, the registry's settings over them
    shader_sets = {m: dict(v) for m, v in SOURCE_SHADER_BLOCKS.items()}
    for m, vals in SOURCE_SHADER_JOIN.items():          # joined to the donor's block, as the registry's settings
        shader_sets.setdefault(m, {}).update(vals)
    for m, vals in (c.get("shader_settings") or {}).items():
        shader_sets.setdefault(m, {}).update(vals)
    if shader_sets:
        # registry shader_settings: {FM4 material: {setting: value}} added to the donor's file (FM4's per-car overrides of
        # Shared.zip's ShaderSettings\Normal.xml)
        ss = dz.get("shadersettings.xml", b"<ShaderSettings>\n</ShaderSettings>").decode("latin-1")
        for m in SOURCE_SHADER_BLOCKS:
            if re.search(rf"<{m}>.*?</{m}>", ss, re.S):
                ss = re.sub(rf"[ \t]*<{m}>.*?</{m}>[ \t]*\r?\n?", "", ss, count=1, flags=re.S)
                prev = rep.get("shader settings")
                rep["shader settings"] = (f"{prev}; " if prev else "") + f"{m}: the source's block, {donor}'s left out"

        def setting(k, v):
            # a colour ([r, g, b, a]: FM4's BrakeColor and the like) or one value
            if isinstance(v, (list, tuple)):
                return f'    <{k} r="{v[0]:.6f}" g="{v[1]:.6f}" b="{v[2]:.6f}" a="{v[3]:.6f}"/>\n'
            return f'    <{k} value="{v:.6f}"/>\n'
        new = {}
        for m, vals in shader_sets.items():
            got = re.search(rf"<{m}>(.*?)</{m}>", ss, re.S)
            if got:
                # the donor's file sets this material already (the Veyron's <tail_light> PaintScale 0.05): the registry's
                # settings join its block, replacing a setting of the same name
                body = "".join(l + "\n" for l in got.group(1).split("\n") if l.strip() and
                               not any(re.match(rf"\s*<{k}\b", l) for k in vals))
                ss = ss[:got.start()] + f"<{m}>\n" + body + "".join(setting(k, v) for k, v in vals.items()) + \
                    f"    </{m}>" + ss[got.end():]
                prev = rep.get("shader settings")
                rep["shader settings"] = (f"{prev}; " if prev else "") + f"{m}: joined {donor}'s own block"
            else:
                new[m] = vals
        blocks = "".join(f"  <{m}>\n" + "".join(setting(k, v) for k, v in vals.items()) + f"  </{m}>\n"
                         for m, vals in new.items())
        (cars_dir / "shadersettings.xml").write_bytes(ss.replace("</ShaderSettings>", blocks + "</ShaderSettings>").encode("latin-1"))
    elif "shadersettings.xml" in dz:
        (cars_dir / "shadersettings.xml").write_bytes(dz["shadersettings.xml"])
    if c.get("wheel_shader_settings"):
        # registry wheel_shader_settings: {FM4 wheel material: {setting: value}} - the wheel's own shader settings,
        # media\wheels\<media>\shadersettings.xml.  FM4 reads a wheel's settings as Shared.zip's Tire\Normal.xml, then
        # game:\media\Wheels\<WheelMediaName>\ShaderSettings.xml (sub_8240A4B0; 33 of FM4's own wheels have one, the BMW
        # M Coupe '02's <rim> PaintScale / specular / CubeScale); the car folder's shadersettings.xml never reaches the
        # wheels (a <rim> PaintScale there changed nothing).  Each material is written for its `_V2` twin too, as every
        # FM4 wheel file does (the BMW M Coupe '02's, the 109 of FM4's DLC packs): the drawn material can be the twin, and a
        # file with only <rim> left the roadster variant's caps at Tire\Normal.xml's values in car select (F10 17574: SpecularPower
        # 6.5, CubeScale 0.2, FresnelScalar 0.7; the BMW's own values show in baseline 1984).  Unset, no file
        def wheel_setting(k, v):
            if isinstance(v, (list, tuple)):
                return f'    <{k} r="{v[0]:.6f}" g="{v[1]:.6f}" b="{v[2]:.6f}" a="{v[3]:.6f}"/>\r\n'
            return f'    <{k} value="{v:.6f}"/>\r\n'
        blocks = OrderedDict()
        for m, vals in c["wheel_shader_settings"].items():
            blocks[m] = vals
            if not m.lower().endswith("_v2"):
                blocks.setdefault(m + "_V2", vals)
        text = "<ShaderSettings>\r\n" + "".join(
            f"  <{m}>\r\n" + "".join(wheel_setting(k, v) for k, v in vals.items()) + f"  </{m}>\r\n"
            for m, vals in blocks.items()) + "</ShaderSettings>\r\n"
        (wdir / "shadersettings.xml").write_bytes(text.encode("latin-1"))
        rep["wheel shader settings"] = ", ".join(f"{m}: " + " ".join(f"{k} {v}" for k, v in vals.items())
                                                 for m, vals in c["wheel_shader_settings"].items())
    for name, data in sorted(src.forged_files.items()):
        # the forged carbon's pictures (build_models), in the car's own folder where badge2 / wood read them
        (cars_dir / name).write_bytes(data)
    md = dz["maxdata.xml"].decode("latin-1")
    bb = re.search(r'<BoundingBox[^>]*MinZ="(-?[\d.]+)"[^>]*MaxZ="(-?[\d.]+)"', md)
    (cars_dir / "physics").mkdir(exist_ok=True)
    # the collision file's z is minus the model's z minus its
    # <BottomCenterWheelbasePos z> (the donor's, kept in <Misc>); mapped in
    # that frame, then brought to the refit standard (hzcar.refit_collision)
    import hzcar
    fz = hzcar.collision_frame_z(md)
    md = model3car.shorten_collision(md, float(bb.group(1)), float(bb.group(2)), -geo["min_z"] - fz, -geo["max_z"] - fz, rep)
    md, line = hzcar.refit_collision(md, hzcar.body_points(
        carbin.Carbin.parse((cars_dir / f"{media.lower()}_lod0.carbin").read_bytes()), fz))
    rep["collision"] += f"; frame offset {fz:+.3f}; {line}"
    (cars_dir / "physics" / "maxdata.xml").write_bytes(md.encode("latin-1"))
    if dash_mode == "analog":
        dash = {}
        rep["digital dash"] = "none: analog dials (needle parts and the cockpit's gauge records, above)"
    elif dash_mode == "own":
        dash = own_dash(zp, media, rep, bool(c.get("dash_paths")), bool(c.get("dash_arcs")),
                        bool(c.get("dash_static_texts")), curves=bool(c.get("dash_curves")))
    else:
        dash = borrowed_dash(media)
        rep["digital dash"] = (f"{DASH_DONOR}'s scene and textures as {media}'s ({len(dash)} files; "
                               f"the .fbf's texture paths renamed)")
        # the FM2023 car's own tach on it (its needle runs over the torque curve's range: the registry's, else
        # the donor's)
        tq = (c.get("physics") or {}).get("torque") or {}
        max_rpm = tq.get("max_rpm") or f.execute(
            "SELECT c.TorqueCurveMaxRPM FROM List_UpgradeEngineCamshaft c JOIN List_UpgradeEngine u ON "
            "u.EngineID=c.EngineID AND u.IsStock=1 WHERE u.Ordinal=? AND c.IsStock=1", (donor_id,)).fetchone()[0]
        dash = dash_reskin(dash, zp, media, float(max_rpm), rep)
    if dash:
        (cars_dir / "digitalgauge").mkdir(exist_ok=True)
    for name, data in dash.items():
        (cars_dir / "digitalgauge" / name).write_bytes(data)
    (cars_dir / "liverymasks").mkdir(exist_ok=True)
    masks = livery_masks(src, rep)
    for k, data in dz.items():
        if k.startswith("liverymasks/"):
            name = k.split("/", 1)[1]
            (cars_dir / "liverymasks" / name).write_bytes(masks.get(name.lower()) or
                                                         (model3car.blank_tga() if name.endswith(".tga") else data))
    for kind, data in sound_tuning(f, c, donor, rep).items():
        folder = {"ET": ("audio", "cars", "Engines", "EngineTuning"), "CMT": ("audio", "cars", "CarModelTuning")}[kind]
        dst = stage.joinpath("media", *folder, f"{media}_{kind}.xml")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    force = getattr(args, "fm2023_sound", None)
    snd = dict(c.get("fm2023_sound") or {}, **({"bank": force} if isinstance(force, str) else {}))
    if fh5:
        # FH5's engines are encrypted granular sample sets (fh5src.engine_sound): the sound donor's sound stays
        rep["engine sound"] = rep.get("engine sound", "the sound donor's") + "; " + fh5src.engine_sound(args.fh5, zp.stem)[1]
        loose_banks = []
    else:
        loose_banks = (fm2023_engine_sound(dict(c, fm2023_sound=snd), args, stage, out_root, rep)
                       if snd.get("bank") and (snd.get("use") or force) else [])
    # thumbnail: FM4's own garage render when there is one (art\Thumbnail_<Id>.png), else drawn here
    th = stage / "media" / "UI" / "Textures" / "Thumbnails" / f"Thumbnail_{car_id}.xds"
    th.parent.mkdir(parents=True, exist_ok=True)
    art = out_root / "art" / f"Thumbnail_{car_id}.png"
    if art.is_file():
        w, h, pic = xds.read_png(art)[:3]
        if (w, h) != (768, 288):
            raise SystemExit(f"{art}: {w}x{h}, a thumbnail is 768x288")
        rep["thumbnail"] = f"FM4's own render ({art.name})"
    else:
        pic = thumbnail(geo["thumb"], wheels, f, donor_id)
        xds.write_png(out_root / f"Thumbnail_{car_id}.png", 768, 288, bytes(pic))
        rep["thumbnail"] = "drawn by the converter from LOD1 (no art\\Thumbnail_<Id>.png yet)"
    th.write_bytes(model3car.thumbnail_xds(pic))
    # database: the donor's rows under the new id; the NSX's lamps, steering wheel and eye (physics space)
    others = hzcar_db.ports_db(model3car.ports_patches()) if model3car.ports_patches() else None
    lamps = {}
    for pid, p in geo["lamps"].items():
        if p:
            lamps[pid] = (p[0], p[1], -p[2])
    lamps[4] = (geo["steering_wheel"][0], geo["steering_wheel"][1], -geo["steering_wheel"][2])
    lamps[9] = (anchor[0], anchor[1], -anchor[2])
    # the wheels (5-8): FM2023's own wheel transforms, so the physics wheelbase / track are the NSX's and each
    # wheel sits in its arch (the R8's put the NSX's 2.2 cm higher rear wheel centre low in the arch)
    tyre_w = {"front": dc_spec("FrontTireWidthMM", c, f, donor_id) / 1000, "rear": dc_spec("RearTireWidthMM", c, f, donor_id) / 1000}
    corners, faces = wheel_corners(src, tyre_w, c.get("track_m"))
    lamps.update(corners)
    rep["CarPartPositions set"] = "; ".join(f"{k}: {v[0]:.4f} {v[1]:.4f} {v[2]:.4f}" for k, v in sorted(lamps.items()))
    # physics space (z negated): eye = PartId 9 + CamCockpitOffset; the wheel stays where it is modelled
    camera = {"CamCockpitOffsetX": round(eye[0] - anchor[0], 6), "CamCockpitOffsetY": round(eye[1] - anchor[1], 6),
              "CamCockpitOffsetZ": round(-eye[2] + anchor[2], 6), "CockpitWheelPositionOffsetX": 0.0,
              "CockpitWheelPositionOffsetY": 0.0, "CockpitWheelPositionOffsetZ": 0.0}
    # registry "hood_camera": the hood (bonnet) camera's CameraOverrides columns, which otherwise stay the donor's.  FM4
    # places that camera at a point of the car's physics plus (0, 0.45 + CamHoodHeightOffset, 0.6 + CamHoodZOffset),
    # physics space, +z forward (CCamHood: sub_82685AC8, sub_826819D0); it has no sideways column.  The donor's values
    # fit the donor's body: a port whose windscreen and bonnet stand elsewhere than the donor's (one port's windscreen
    # 24 cm further forward and 6 cm higher than its donor's) had its camera behind the scuttle, low, the near body
    # seen from inside.  Move it by the windscreen base's offset from the donor's.  Absent: the donor's values, as
    # every port before.
    hood = c.get("hood_camera")
    # SOURCE_FIRST: FM4's own placement against the car's built windscreen
    # (windscreen_base, HOOD_CAM_UP / HOOD_CAM_FWD); a registry hood_camera still wins
    wbase = windscreen_base([files.get(f"{media.lower()}_cockpit.carbin"), files.get(f"{media.lower()}_lod0.carbin")])
    hood_how = "registry hood_camera" if hood else "the donor's"
    if SOURCE_FIRST and not hood and wbase is not None:
        hood_how, clamped = "FM4's placement over the built windscreen's base", []
        for k, v in (("CamHoodHeightOffset", wbase[0] + HOOD_CAM_UP - HOOD_CAM_FIXED[0]),
                     ("CamHoodZOffset", wbase[1] + HOOD_CAM_FWD - HOOD_CAM_FIXED[1])):
            lo_, hi_ = HOOD_CAM_COLUMNS[k]
            camera[k] = round(min(hi_, max(lo_, v)), 4)
            if camera[k] != round(v, 4):
                clamped.append(f"{k} {v:.4f} clamped to FM4's {lo_}..{hi_}")
        if clamped:
            hood_how += " (" + "; ".join(clamped) + ")"
    if hood:
        bad = sorted(set(hood) - {"CamHoodHeightOffset", "CamHoodZOffset", "CamHoodPitchOffset"})
        if bad:
            raise ConvError(f"registry hood_camera: unknown columns {bad}")
        camera.update({k: float(v) for k, v in hood.items()})
    # registry "chase_camera": the chase cameras' CameraOverrides columns (CHASE_CAM_COLUMNS), which otherwise stay the
    # donor's.  A non-zero value replaces FM4's global chase setting for that car; 0 keeps the global (502 of FM4's 503
    # disc rows are 0, the Hummer H1 the one override).  A donor with its own row
    # passes it on unless this key sets the columns.  Absent: the donor's values, as every port before
    chase = c.get("chase_camera")
    if chase:
        bad = sorted(set(chase) - set(CHASE_CAM_COLUMNS))
        if bad:
            raise ConvError(f"registry chase_camera: unknown columns {bad}")
        camera.update({k: float(v) for k, v in chase.items()})
    rep["CameraOverrides set"] = ", ".join(f"{k} {v}" for k, v in camera.items())
    # registry "wheel_id": the car's own List_Wheels ID, pinned when another port's search from 11000 + car id would end on
    # the same free id (no other newer port may name the same one)
    if c.get("wheel_id") is not None:
        dup = [o["media"] for o in load_registry()["cars"] if o is not c and o["media"] != media
               and o.get("wheel_id") == c["wheel_id"]]
        if dup:
            raise ConvError(f"registry wheel_id {c['wheel_id']} is also {dup}'s")
    rows = model3car.clone_rows(f, others, donor_id, car_id, media, c["string_names"], c["year"], c["offer"],
                                int(c["offer_id"], 16), c["mapping_id"], lamps, rep, wheel=True, camera=camera,
                                wheel_id=c.get("wheel_id"), engine_id=c.get("engine_id"),
                                drivetrain_id=c.get("drivetrain_id"))
    # the hood camera against FM4's own placement, every port (a report line: no pack changes)
    cam_row = (rows.get("CameraOverrides") or [{}])[0]
    if wbase is None:
        rep["hood camera"] = f"{hood_how}; no glassF in the built cockpit / LOD0 files: not checked against FM4's placement"
    elif "CamHoodHeightOffset" in cam_row:
        up_ = HOOD_CAM_FIXED[0] + cam_row["CamHoodHeightOffset"] - wbase[0]
        fw_ = HOOD_CAM_FIXED[1] + cam_row["CamHoodZOffset"] - wbase[1]
        out_ = not (HOOD_CAM_BAND[0][0] <= up_ <= HOOD_CAM_BAND[0][1] and HOOD_CAM_BAND[1][0] <= fw_ <= HOOD_CAM_BAND[1][1])
        warn_ = "WARNING: outside the band of FM4's own cars; " if out_ else ""
        rep["hood camera"] = (
            f"{warn_}CamHoodHeightOffset {cam_row['CamHoodHeightOffset']:.4f}, "
            f"CamHoodZOffset {cam_row['CamHoodZOffset']:.4f} ({hood_how}): {up_:+.3f} m over the built windscreen's base "
            f"(y {wbase[0]:.3f}), {fw_:+.3f} ahead of it (forward {wbase[1]:+.3f}); FM4's own cars {HOOD_CAM_UP:+.3f} / "
            f"{HOOD_CAM_FWD:+.3f}, 10th..90th percentile {HOOD_CAM_BAND[0][0]:+.3f}..{HOOD_CAM_BAND[0][1]:+.3f} over, "
            f"{HOOD_CAM_BAND[1][0]:+.3f}..{HOOD_CAM_BAND[1][1]:+.3f} ahead")
    dc = rows["Data_Car"][0]
    # clone_rows keeps the donor's HasLivery / HasRaceLivery (livery=False): a car with a livery flag shows
    # no player paint (the NSX white in every colour)
    for k, v in c.get("data_car", {}).items():
        if k not in dc:
            raise SystemExit(f"Data_Car has no column {k}")
        dc[k] = v
    # a make FM4ever added (hzmakes.py; the 2017 Alpine A110 on Alpine 109): MakeName is the make row's name, and the
    # pack carries the make's List_CarMake row as the Horizon ports do (hzcar_db: every car screen reads the make)
    if dc["MakeID"] in {m["id"] for m in hzmakes.load_registry().get("makes", [])}:
        mk = f.execute("SELECT * FROM List_CarMake WHERE ID=?", (dc["MakeID"],))
        cols = [d[0] for d in mk.description]
        rows["List_CarMake"] = [OrderedDict(zip(cols, mk.fetchone()))]
        dc["MakeName"] = rows["List_CarMake"][0]["DisplayName"]
        rep["make row"] = f"List_CarMake {dc['MakeID']} (a make FM4ever added; the shared strings pack has the same row)"
    # List_UpgradeEngine / List_UpgradeDrivetrain carry the
    # car's make id (all 750 / 750 FM4 rows), not the donor's
    n_make = 0
    for t in ("List_UpgradeEngine", "List_UpgradeDrivetrain"):
        for r in rows.get(t, []):
            for col in r:
                if col.lower() == "manufacturerid" and r[col] != dc["MakeID"]:
                    r[col] = dc["MakeID"]
                    n_make += 1
    if n_make:
        rep["engine / drivetrain make"] = f"ManufacturerID -> make {dc['MakeID']} in {n_make} rows (the donor's before)"
    # the car's own factory paints (registry "colours": "fm2023"), else the donor's
    paint_swatches = []
    donor_stripe_rows = rows.get("StripeColors")         # the donor's (factory_colours replaces the list with its own)





    if c.get("colours") == "fm2023":
        clib = source_lib()
        try:
            for seq in factory_colours(zp, clib, car_id, rows, f, rep, c.get("colours_extra", ()), c.get("colours_own", True),
                                       {k.lower(): v for k, v in (c.get("colour_rgb") or {}).items()},
                                       c.get("stripe_paint"), c.get("stripe_schemes"), c.get("colours_first"),
                                       c.get("colours_drop", ()), swatches=paint_swatches):
                (cars_dir / f"colorshadersettings{seq}.xml").write_text(MATTE_COLOUR_SETTINGS, encoding="latin-1")
        finally:
            clib.close()










    # registry "donor_stripes": false - the donor's StripeColors rows left out.  FM4's livery render lays a factory colour's
    # stripe tint over every opaque texel of the paint shader, so badges baked on the paint take the donor's
    # stripe colours: an R8's red (A40001) on colour 1 turned a port's lime-green scripts red.  Without rows the texels show
    # their own colour, as on most FM4 cars (no StripeColors)
    # SOURCE_FIRST: left out by default (the car's own stripes come from its own keys: stripe_paint, stripe_schemes,
    # colours_extra "stripe", each of which writes its own rows); registry donor_stripes true keeps them
    donor_stripes = c.get("donor_stripes", False if SOURCE_FIRST else None)
    if (donor_stripes is False and not c.get("stripe_paint") and not c.get("stripe_schemes")
            and (not SOURCE_FIRST or rows.get("StripeColors") is donor_stripe_rows)):
        dropped = len(rows.pop("StripeColors", None) or [])
        rep["stripe colour"] = (f"none: the donor's {dropped} StripeColors rows left out ("
                                f"{'registry donor_stripes' if 'donor_stripes' in c else 'source first'})")
    apply_physics(f, rows, c, corners, faces, donor_id, rep)
    # the stance as built: the roof over the ground the tyres stand on against the maker's height, and each tyre
    # top's gap under its arch lip (built_stance, the audit's measure)
    tyre_r = {a: dc[f"{w}WheelDiameterIN"] * 0.0127 + dc[f"{w}TireWidthMM"] / 1000 * dc[f"{w}TireAspect"] / 100
              for a, w in (("F", "Front"), ("R", "Rear"))}
    hubs = {"F": ((corners[5][1] + corners[6][1]) / 2, -(corners[5][2] + corners[6][2]) / 2),
            "R": ((corners[7][1] + corners[8][1]) / 2, -(corners[7][2] + corners[8][2]) / 2)}
    stance = built_stance(files[f"{media.lower()}_lod0.carbin"], hubs, tyre_r)
    # registry stance_gaps_mm {"front": mm, "rear": mm}: the tyre-top gap under the arch lip measured by hand where
    # built_stance reads none (an arch closed by a liner: the Centenario's read -329 / -336), at the fender's outer edge;
    # the ride floor then works on that axle.  Used only where the automatic reading is None; unset, as before
    by_hand = set()
    for a, k in (("F", "front"), ("R", "rear")):
        if stance["gap_mm"][a] is None and (c.get("stance_gaps_mm") or {}).get(k) is not None:
            stance["gap_mm"][a] = float(c["stance_gaps_mm"][k])
            by_hand.add(a)
    maker_h = (c.get("wheel_centres_from_height") or {}).get("height_m")
    gap_txt = " / ".join((f"{stance['gap_mm'][a]:.0f} (by hand, registry stance_gaps_mm)" if a in by_hand else
                          f"{stance['gap_mm'][a]:.0f}") if stance["gap_mm"][a] is not None else "closed arch"
                         if stance["raw_mm"][a] is None else f"liner ({stance['raw_mm'][a]:.0f}: no reading)" for a in "FR")
    rep["stance (built body)"] = (f"height {stance['height_mm']:.0f} mm" + (
        f" (maker {maker_h * 1000:.0f}, {stance['height_mm'] - maker_h * 1000:+.0f})" if maker_h else
        " (no maker's height in the registry)") + f"; tyre top under the arch lip front / rear {gap_txt} mm")
    # the ride floor (registry "ride_floor"; on by default from offer RIDE_FLOOR_FROM_OFFER):
    # the upgrade springs lower the car at most to RIDE_FLOOR_MARGIN of tyre-top gap at each
    # axle. FM4 draws a wheel at the ground + its radius with the ground the ride height
    # under the body, so a ride height d lower raises the tyre d in its arch
    ride_floor = None
    if c.get("ride_floor", c["offer"] >= RIDE_FLOOR_FROM_OFFER):
        sd = next(r for r in rows["List_UpgradeSpringDamper"] if r["IsStock"] == 1)
        ride_floor, got = {}, []
        for side, a in (("Front", "F"), ("Rear", "R")):
            st_rh = next(x for x in rows["List_SpringDamperPhysics"]
                         if x["SpringDamperPhysicsID"] == sd[f"{side}SpringDamperPhysicsID"])["DefRideHeight"]
            g = stance["gap_mm"][a]
            if g is None:
                ride_floor[side] = None
                got.append(f"{side.lower()} none (no lip reading: judge this axle by eye)")
                continue
            drop = max(0.0, g / 1000 - RIDE_FLOOR_MARGIN)
            ride_floor[side] = math.ceil(round((st_rh - drop) * 1e4, 6)) / 1e4
            got.append(f"{side.lower()} {ride_floor[side]:.4f} (stock {st_rh}, at most {drop * 1000:.0f} mm lower)")
        rep["ride floor"] = (f"the upgrade springs' ride heights no lower than: " + ", ".join(got) +
                             f" (tyre top {RIDE_FLOOR_MARGIN * 1000:.0f} mm under the arch lip at most)")
    # the PI, class and five ratings the game computes for the owned stock car (fm4_debug_pi_log, the
    # method), once measured: the dealership card is then the owned car's
    for k, v in (c.get("measured") or {}).get("Data_Car", {}).items():
        if k not in dc:
            raise SystemExit(f"Data_Car has no column {k}")
        dc[k] = v
    # no FM4 card is above R1 (class 9; X is for upgraded owned cars): a port the game rates there is trimmed into R1, as
    # Turn 10 kept its prototypes, never shown as X at the dealer (hzcar_db's rule)
    if (c.get("measured") or {}).get("Data_Car") and int(dc.get("ClassID") or 0) > 9:
        raise SystemExit(f"measured ClassID {dc['ClassID']} (PI {dc.get('PerformanceIndex')}) is above R1, which no FM4 "
                         f"card is: trim the port's physics into R1")
    # aftermarket parts (registry "upgrades" and "kits"; fm4upgrades.py): FM4's upgrade tree over the stock rows,
    # then a body-kit row for each kit part the model carries.  The stock rows keep their values (only some
    # stock levels change, as FM4's rules tie a level to the part), so the stock car's PI stays the measured one.
    up = up_spec
    if up or kits:
        import fm4upgrades

        def stock_id(t, col):
            return next(r[col] for r in rows[t] if r["IsStock"] == 1)
        ids = {"car": car_id, "carbody": stock_id("List_UpgradeCarBody", "CarBodyID"),
               "engine": stock_id("List_UpgradeEngine", "EngineID"),
               "drivetrain": stock_id("List_UpgradeDrivetrain", "DrivetrainID")}
        try:
            # part makers by FM4's convention (fm4upgrades doc): the car's own make on performance parts and
            # street / sport kits, Forza on race kits; registry "part_maker" overrides the make's
            maker, maker_why = fm4upgrades.part_maker(f, dc["MakeID"], c.get("part_maker"))
            rep["part maker"] = f"{maker} ({maker_why})"
            if up:
                fm4upgrades.upgrade_tree(f, rows, ids, rep, up["engine_template"], up.get("body_template", donor),
                                         rim_steps=up.get("rim_steps"), tyre_steps=up.get("tyre_steps"),
                                         race_chassis=bool(kits.get("roll_cage")),
                                         lhd=geo["steering_wheel"][0] < 0, maker=maker,
                                         supercharger_template=up.get("supercharger_template"), ride_floor=ride_floor)
                # each axle's drop at each spring level (stock less the level's lowest ride height)
                sp = {x["SpringDamperPhysicsID"]: x for x in rows["List_SpringDamperPhysics"]}
                st_sd = next(r for r in rows["List_UpgradeSpringDamper"] if r["IsStock"] == 1)
                drops = []
                for r in sorted((r for r in rows["List_UpgradeSpringDamper"] if r["IsStock"] == 0), key=lambda r: r["Level"]):
                    drops.append(f"L{r['Level']} " + " / ".join(
                        f"{(sp[st_sd[k]]['DefRideHeight'] - min(sp[r[k]]['MinRideHeight'], sp[r[k]]['DefRideHeight'])) * 1000:.0f}"
                        for k in ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID")))
                if drops:
                    rep["springs' drop (mm, front / rear)"] = ", ".join(drops)
            if offered_slots(kits):
                mass = next(r["Mass"] for r in rows["List_UpgradeCarBodyWeight"] if r["IsStock"] == 1)
                fm4upgrades.kit_rows(f, rows, ids, offered_slots(kits), rep, mass, maker=maker)
        except fm4upgrades.UpgradeError as e:
            raise SystemExit(f"upgrades: {e}")
        n_up = sum(1 for t, rs in rows.items() if t.startswith("List_Upgrade") for r in rs if r.get("IsStock") == 0)
        rep["upgrade rows"] = f"{n_up} (FM4's tree and the kits above)"
    patch = stage / "media" / "db" / "patch" / f"{c['offer'] * 1000}_merge.slt"
    hzcar_db.write_patch(f, rows, patch)
    probs, notes = hzcar_db.check_car(fm4_db(), patch, car_id, donor_id)
    for n in notes:
        print("  " + n)
    # stock parts only: an upgrade category whose donor rows are all upgrades (the R8's turbo and
    # intercooler kits on its naturally aspirated engine) has no row left, as intended
    def upgrade_only(table):
        cols = [r[1] for r in f.execute(f"PRAGMA table_info([{table}])")]
        if "IsStock" not in cols:
            return False
        key = next((k for k in ("Ordinal", "EngineID", "DrivetrainID", "CarBodyID") if k in cols), None)
        if key is None:
            return False
        ids = {"Ordinal": donor_id}
        dv = rows_donor_keys.get(key)
        if dv is None:
            return False
        got = f.execute(f"SELECT IsStock FROM [{table}] WHERE [{key}] IN ({','.join('?' * len(dv))})", tuple(dv)).fetchall()
        return bool(got) and not any(r[0] == 1 for r in got)
    rows_donor_keys = {"Ordinal": [donor_id],
                       # the stock engine only: the port keeps no engine swap (the Cayman R '12's swap engine has
                       # its own stock twin turbo, which made the stock engine's turbo kits look like stock parts)
                       "EngineID": [r[0] for r in f.execute("SELECT EngineID FROM List_UpgradeEngine WHERE Ordinal=? "
                                                            "AND IsStock=1", (donor_id,))],
                       "DrivetrainID": [r[0] for r in f.execute("SELECT DrivetrainID FROM List_UpgradeDrivetrain WHERE Ordinal=?", (donor_id,))],
                       "CarBodyID": [r[0] for r in f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=?", (donor_id,))]}
    # (and a naturally aspirated port's charger tables: natural_aspiration left the donor's stock charger out)
    natural = bool((c.get("physics") or {}).get("naturally_aspirated"))
    accepted = [p for p in probs if (m := re.match(r"(List_Upgrade\w+): the sibling has \d+ rows, the port none$", p))
                and (upgrade_only(m.group(1)) or (natural and m.group(1) in CHARGER_TABLES))]
    if accepted:
        rep["upgrade categories with no stock part (left out)"] = sorted({p.split(":")[0] for p in accepted})
    probs = [p for p in probs if p not in accepted]
    if probs:
        raise SystemExit("database check: " + "; ".join(probs[:5]))



























    # registry tire_stripe (TIRE_SETS): the car's own copies of FM4's tyre sets, their sidewalls with the band
    ts = c.get("tire_stripe")
    if ts:
        rgb = [int(v) for v in ts["rgb"]][:3]
        band = [float(v) for v in ts["band"]][:2]
        if len(rgb) != 3 or len(band) != 2 or not 0.0 <= band[0] < band[1] <= 1.0:
            raise ConvError(f"registry tire_stripe: rgb {ts.get('rgb')} / band {ts.get('band')} (fractions 0..1, rim to shoulder)")
        parts = []
        for t in TIRE_SETS:
            files = tire_set_files(t)
            dst = stage / "media" / "wheels" / f"Tire{t.upper()}{media}"
            dst.mkdir(parents=True, exist_ok=True)
            for name in [k for k in files if k.endswith(".carbin")]:
                files[name] = tire_one_strip_a_side(files[name], parts)
            clr, nrm = tire_stripe_pictures(files, t, rgb, band, parts)
            for name, data in sorted(files.items()):
                if name.endswith((".html", ".txt", ".xml")):
                    continue
                if name.endswith(".carbin"):
                    name = f"tire{t}{media.lower()}.carbin"
                elif name == f"sidewall{t}_clr.xds":
                    data = clr
                elif name == f"sidewall{t}_nrm.xds":
                    data = nrm
                (dst / name).write_bytes(data)
        rep["tire stripe"] = (f"{tuple(rgb)} at radius fraction {band[0]:g}..{band[1]:g} (rim 0, shoulder 1): media/wheels/"
                              f"Tire<A|B|C>{media}/, FM4's three tyre sets with their sidewalls in colour: " + "; ".join(parts))
    # package (installed form), as model3car.py / hzcar.py write them; names from the shared strings pack
    dzp = pkg / "Media" / "DLCZips"
    dzp.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{c['offer']}.puboffer").write_bytes(b" \r\n")
    ents = [(p.relative_to(stage).as_posix(), p.read_bytes())
            for p in sorted((p for p in stage.rglob("*") if p.is_file()), key=lambda p: p.relative_to(stage).as_posix().lower())]
    main_zip = dzp / f"{c['offer']}_pri_65.zip"
    write_zip(main_zip, ents, deflate=CAR_PACKAGE_DEFLATE)      # Deflate: FM4 reads car packages so
    check_layout(main_zip)
    (dzp / f"{c['offer']}_pri_65").mkdir(exist_ok=True)
    for rel, data in loose_banks:
        dst = dzp / f"{c['offer']}_pri_65" / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    if c.get("rim_paint"):
        # registry rim_paint: "body" - the car's stock wheel (List_Wheels.MediaName = the car's media) takes the player's body
        # paint as its rim tint while its rims are unpainted: FM4ever's game hook (fm4\src\game\rim_paint.cpp) reads this
        # file beside the zip; FM4 never asks for it.  The wheel's tinted parts are `rim` texels at alpha 0 (white for the
        # paint's own colour), the rest alpha 255 or another material.  Unset, no file
        if c["rim_paint"] != "body":
            raise SystemExit(f"registry rim_paint {c['rim_paint']!r}: only \"body\" is known")
        dst = dzp / f"{c['offer']}_pri_65" / "Media" / "Wheels" / media / "RimPaint.xml"
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(RIM_PAINT_FILE)
        rep["rim paint"] = f"the body paint on the rims (loose Media/Wheels/{media}/RimPaint.xml)"
    if c.get("wheel_rear"):
        # registry wheel_rear: FM4 loads the `_rightside` model into its second wheel slot and then binds the two slots
        # left / right; FM4ever's game hook (fm4\src\game\rear_wheel.cpp) reads this file beside the zip and keeps the
        # slots front / rear for this wheel.  FM4 never asks for it.  Unset, no file
        dst = dzp / f"{c['offer']}_pri_65" / "Media" / "Wheels" / media / "RearWheel.xml"
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(REAR_WHEEL_FILE)
        rep["rear wheel marker"] = (f"loose Media/Wheels/{media}/RearWheel.xml: the {media}_rightside model on the rear "
                                    f"axle")










































    (pack_root / f"{c['package']}.header").write_bytes(model3car.content_header(c["package"], c["name"], 0))
    lines = [f"== {media} ({c['name']}): {fh5src.GAME_NAME + ' ' + zp.stem if fh5 else 'Forza Motorsport 2023 ' + c['source']} "
             f"on {donor}"]
    lines += [f"  {k}: {v}" for k, v in rep.items()]
    lines.append(f"  package {pkg} ({main_zip.stat().st_size:,} bytes, {len(ents)} files)")
    # the source car's scene file read (carscene.py; a development report here, not written under FM4ever Setup):
    # which part files the source game draws as stock, as add-ons over them or in their place, per upgrade, in parts.txt
    # beside this report; the pack is the same with or without it
    if not os.environ.get("FM4_DATA"):
        try:
            import carscene
        except ImportError:
            carscene = None
        if carscene is not None:
            text, why = carscene.report_file(zp, f"{media} from {zp.name}")
            (out_root / "parts.txt").write_text(text or f"the car scene file not read: {why}\n", encoding="utf-8")
            lines.append(f"  part files: {out_root / 'parts.txt'}" + ("" if text else f" (not read: {why})"))
    if kit_table_text is not None and not os.environ.get("FM4_DATA"):
        (out_root / "kits_table.txt").write_text(kit_table_text, encoding="utf-8")
        lines.append(f"  kit decisions: {out_root / 'kits_table.txt'}")
    (out_root / "report.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    return 0


def pack_dir(args, c):
    return Path(args.out) / c["media"] / "pack" / c["package"]


























































































































































SHARED_KEY_TABLES = ("Data_Engine", "Data_Drivetrain", "List_TorqueCurve")   # + every List_UpgradeEngine* / Drivetrain*


def shared_row_problems(c, out):
    """Engine, drivetrain and torque-curve rows of this port's database patch whose key another
    port's patch (the other newer ports', the Horizon ports', FM4's download packs') also
    defines with other values. FM4 merges every installed patch into one database, so such a
    key keeps one row and the cars sharing it get the same engine: the Valkyrie, the Jesko
    and the hypercar all on 1028. An identical row (a donor's curve copied the same) changes
    nothing and passes. The comparison runs in SQLite (ATTACH, EXCEPT)."""
    import sqlite3
    own = sorted((Path(out) / c["media"] / "stage" / "media" / "db" / "patch").glob("*_merge.slt"))
    if not own:
        return []
    others = [p for p in sorted((DATA / "mods" / "newer").glob("*/stage/media/db/patch/*_merge.slt"))
              if p.parts[-6].lower() != c["media"].lower()]
    others += [p for p in model3car.ports_patches()]
    others += sorted((DATA / "horizon" / "fm4dlc").glob("*/main/media/db/patch/*_merge.slt"))
    con = sqlite3.connect(f"file:{own[0]}?mode=ro", uri=True)
    tables = [t for (t,) in con.execute("SELECT name FROM sqlite_master WHERE type='table'")
              if t in SHARED_KEY_TABLES or t.startswith(("List_UpgradeEngine", "List_UpgradeDrivetrain"))]
    cols = {t: [r[1] for r in con.execute(f"PRAGMA table_info([{t}])")] for t in tables}
    problems = []
    for i, p in enumerate(others):
        if p.resolve() == own[0].resolve():
            continue
        con.execute("ATTACH DATABASE ? AS o", (f"file:{p}?mode=ro",))
        try:
            have = {t for (t,) in con.execute("SELECT name FROM o.sqlite_master WHERE type='table'")}
            for t in tables:
                if t not in have or not cols[t]:
                    continue
                theirs = {r[1] for r in con.execute(f"PRAGMA o.table_info([{t}])")}
                common = [k for k in cols[t] if k in theirs]
                key = cols[t][0]
                if key not in theirs:
                    continue
                sel = ", ".join(f"[{k}]" for k in common)
                clash = [r[0] for r in con.execute(
                    f"SELECT [{key}] FROM (SELECT {sel} FROM main.[{t}] WHERE [{key}] IN (SELECT [{key}] FROM o.[{t}]) "
                    f"EXCEPT SELECT {sel} FROM o.[{t}])")]
                if clash:
                    problems.append(f"{t} {key} {sorted(clash)[:4]}{' ...' if len(clash) > 4 else ''} also in "
                                    f"{p.parts[-6] if 'stage' in p.parts else p.name} with other values: in game one "
                                    f"car's row wins for both (registry engine_id / a free id)")
        finally:
            con.execute("DETACH DATABASE o")
    con.close()
    return problems


def verify(args):
    import hzcar
    c = entry_of(load_registry(), args.media)
    ns = argparse.Namespace(pack=str(pack_dir(args, c)), sibling=c["templates"],
                            fm4_root=str(DATA / "extracted" / "disc1"), materials=str(DATA / "horizon" / "fm4_material_names.txt"),
                            tmp=str(Path(args.out) / "_tmp"), fm4_db=str(DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt"),
                            fm4_patches=None, registry=None,
                            # registry dash_static_texts: the build keeps static texts' words as the .fbf default text on
                            # purpose (own_dash static_defaults), so verify allows them
                            dash_defaults=bool(c.get("dash_static_texts")))
    # The donor is only a comparison: an upgrade category it has and the port lacks (the build leaves out
    # the R8's turbo and intercooler kits, all upgrades) is a warning, as in hzbatch.py.
    import contextlib, io, hzbatch
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        hzcar.verify(ns)
    text = buf.getvalue()
    problems, warnings = hzbatch.classify_verify(text)
    # Every HT of the pack names 1..15 burbles and backfires (0 crashes FM4: rand % 0 picks an unset emission)
    from fzip import FZip
    for zp in Path(ns.pack).glob("Media/DLCZips/*_pri_65.zip"):
        z = FZip(zp)
        for i in z.infos(["*/harmonictuning/*.xml"]):
            for nb, nk in re.findall(rb'<Wavebank [^>]*burbles="(\d+)" backfires="(\d+)"', z.read(i)):
                if not (1 <= int(nb) <= 15 and 1 <= int(nk) <= 15):
                    problems.append(f"{i.filename}: burbles={int(nb)} backfires={int(nk)} (FM4 needs 1..15 of each)")
        z.close()
    # no other port's (or download pack's) different engine / drivetrain / torque-curve row under one of this car's keys
    problems += shared_row_problems(c, args.out)




    print("\n".join(l for l in text.splitlines() if not l.strip().startswith("PROBLEM ")
                    and not re.match(r"\d+ problem\(s\)$", l.strip())))
    for w in warnings:
        print("  warning: " + w)
    for p in problems:
        print("  PROBLEM " + p)
    print(f"{len(problems)} problem(s), {len(warnings)} warning(s)")
    return 1 if problems else 0


def install(args, remove=False):
    import hzcar
    c = entry_of(load_registry(), args.media)
    hzcar.guard_profile(args.root, args.allow_player_profile)
    if remove:
        rc = hzcar.uninstall(argparse.Namespace(root=args.root, package=c["package"],
                                                allow_player_profile=args.allow_player_profile))
    else:
        rc = hzcar.install(argparse.Namespace(root=args.root, pack=str(pack_dir(args, c)), license=None,
                                              allow_player_profile=args.allow_player_profile))



    return rc


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("allocate")
    p.add_argument("--write", action="store_true")
    for name in ("build", "verify"):
        p = sub.add_parser(name)
        p.add_argument("media")
        p.add_argument("--out", default=str(DATA / "mods" / "newer"))
        if name == "build":
            # the player's FM2023 install; DEFAULT_FM2023 (FM4_FM2023) only for runs by hand: FM4ever Setup's staging
            # (FM4_DATA) passes the folder its scan found, and never falls back to another
            p.add_argument("--fm2023")
            # a car whose registry "source_game" is "fm7": the folder holding the player's FM7 `media` folder (fm7src.py)
            p.add_argument("--fm7")
            # a car whose registry "game" is "fh5": the folder holding the player's Forza Horizon 5 `media` folder
            p.add_argument("--fh5")
            # the source game for this build in place of the registry's "game" (a candidate from another game's zip of the
            # same car; build it with --out in scratch, never over the car's own pack)
            p.add_argument("--source", choices=("fm2023", "fm7", "fh5"))
            # FM4ever Setup: the content store's 00000002 folder, where FM4's downloaded packs are installed (a donor or
            # template from a download is read there, model3car.fm4_pack_zip)
            p.add_argument("--fm4-store")
            # A candidate build with the car's FM2023 sound while its registry "fm2023_sound" still has "use":
            # false (the player listens first; a car's sound changes only with their yes, then "use": true); with a
            # bank name, that FM2023 bank instead of the registry's (a second candidate)
            p.add_argument("--fm2023-sound", nargs="?", const=True, default=None)
    for name in ("install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("media")
        p.add_argument("root")
        p.add_argument("--out", default=str(DATA / "mods" / "newer"))
        p.add_argument("--allow-player-profile", action="store_true")









    args = ap.parse_args()
    try:
        if args.cmd == "allocate":
            return cmd_allocate(args)
        if args.cmd == "build":
            return build(args)
        if args.cmd == "verify":
            return verify(args)
        if args.cmd == "install":
            return install(args)
        if args.cmd == "uninstall":
            return install(args, remove=True)




    except (ConvError, model3car.RomError) as e:
        raise SystemExit(str(e))
    return 1


if __name__ == "__main__":
    sys.exit(main())
