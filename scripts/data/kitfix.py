#!/usr/bin/env python3
"""Fixes of ported cars' aftermarket (kit) parts and of the body round a removable bumper, opt-in per car: the
registry's `kit_fixes` names which of a car's fixes its build applies.

    python kitfix.py list                                   the cars and their fixes
    python kitfix.py apply <MediaName> <fix,...> <in dir> <out dir>
                                                            apply fixes to the FM4 .carbin files of one built car

The fixes (the operations are shared; each car's table below says where, with the evidence):
  tow_hook      a race bumper's tow hook that FM4 doesn't draw red: its triangles take FM4's race_kit_red, the material
                of FM4's own race tow hooks, on one point (uv) of an opaque red swatch of our own pixels
                (swatch) in a region of the body sheets no other body-sheet material samples. race_kit_red
                (pixel shader 8E39781009A79A81) draws its red where the texel is see-through only while the
                car has no livery; on a car with a livery or vinyls FM4 bakes the paint into the sheet's
                colour and sets pixel bool b134, and the shader then draws the texel's colour (a see-through
                spot shows the paint). An opaque red texel is red either way; (128, 0, 0) draws as FM4's own
                hook red (the Solstice's hook over a see-through texel (95, 16, 16), over the swatch (96, 16,
                16)). An entry with uv and no swatch (an older one) points at a see-through spot, red only
                without a livery; without uv only the material changes. `lods` limits an entry to those LODs.
  lamp_cover    a clear lamp cover sampling a red / orange lens texel (as on the FH2 Alpine A110): its UVs onto a clear lens texel.
  blank_trim    kit trim (misc / black / plastic2 / matte_colors) on a blank white spot of the sheet: onto a black cell.
  stripe_kit    a kit on the paint material over opaque texels on a car with factory stripe tints: FM4 replaces every
                opaque paint texel with the stripe colour, so the piece goes to plastic2 (keeps its texel's colour);
                or any piece on a stripe-coloured material that should keep its texels' colours (`to` names the
                material; `uvbox` (u0, v0, u1, v1) picks the triangles whose UVs lie in it).
  paint_wing    a race wing on the paint material over a see-through texel (body colour): plastic2 on a black cell.
  paint_kit     any other kit piece on the paint material over a see-through texel, drawn in the body colour where the
                piece has a colour of its own (lamp covers): a non-paint material on a cell (or a swatch) of that colour.
  bumper_strip  the stock bumper's baked shade on the body round a removable bumper made to follow the bumper: the body
                strip next to the bumper leaves the always-drawn body; a copy as it is (the shade kept) goes into the
                stock bumper and each listed kit bumper, a copy with the shade lifted to the body's level just outside
                the strip into a new part named after the slot's removal row (BumperFz / BumperRz), which FM4 draws only
                when that row is fitted (its part list shows the fitted row's part string and hides the slot's others).
                Replaces bumper_shade on a car, or runs after it (after_shade). `parts` / `materials` name the
                always-drawn parts (default the body) and their materials the strip is taken from; `lift_floor`
                "median" lifts the removal copy at least to the paint's median; `blend` "smooth" with `full_to`
                fades the lift from whole (within full_to) to nothing at the strip's edge; `lobe` moves the copy's
                ambient toward FM4's open-surface lobe for its normal instead of scaling it.
  mirror_part   a part's mirror copy (x -> -x) added to another part, drawn only with it (a single exhaust tip copied
                into the empty second opening of a dual-exhaust kit bumper).
  kit_badge     a kit bumper's badge whose UVs are the stock badge's shape moved off the picture: moved back onto the
                stock badge's UVs (the same shape; the offset measured per LOD from the stock part).
  kit_shade     blotchy baked ambient (per-vertex SH) on a kit panel: pulled toward the panel's median.
  bumper_shade  the stock bumper's baked shade on the body round a removable bumper: the body's per-vertex ambient
                within a radius of that bumper lifted toward FM4's level (the body's median x the ratio FM4's own
                removable bumpers keep, 0.86), fading with distance.
  panel_dent    a dented patch on one side of a mirror-symmetric panel (the source model's own fault): its vertices set
                back on the surface of the panel's other side, mirrored (depth, normal, baked ambient).

Selections are made in model space at every LOD the part has (the LOD0 file and the lower-LOD file), on the kit part's
own triangles (those its stock part doesn't share, positions welded at 0.5 mm), so a fix follows the geometry, not one
LOD's UVs.  Stdlib only.  Our own analysis; no code copied.
"""
import argparse
import math
import re
import struct
import sys
from collections import Counter, OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                     # noqa: E402
import car_native                                 # noqa: E402
import carcut                                     # noqa: E402
from carbin import CarbinError                    # noqa: E402

FIXES = ("tow_hook", "lamp_cover", "blank_trim", "stripe_kit", "paint_wing", "kit_badge", "kit_shade", "bumper_shade",
         "paint_kit", "bumper_strip", "mirror_part", "panel_dent")
WELD = 2000.0                                     # 0.5 mm
FM4_REMOVABLE_RATIO = 0.86                        # FM4's 30 removable-bumper classics: body c00 within 4 cm of the
                                                  # bumper / the body's median, median 0.86 
PANEL_MATERIALS = ["body", "body_2"]              # bumper_shade lifts the painted panels only (lamps, exhausts and
                                                  # trim keep their shade)
KIT_RE = re.compile(r"^(bumperf|bumperr|wing|skirt|hood|cagerace)", re.I)


def box(x0, x1, y0, y1, z0, z1, pad=0.01):
    return ((x0 - pad, y0 - pad, z0 - pad), (x1 + pad, y1 + pad, z1 + pad))


BODY_SHEETS = ("nodamage_lod0.xds", "nodamage.xds", "damage_lod0.xds", "damage.xds")
HOOK_RED = (128, 0, 0, 255)


def _hook(uv, k=32, part="bumperFrace", material="race_kit_red", box=None, sheet=2048):
    """a tow_hook entry: the hook's triangles onto uv, the centre of a k x k texel swatch (of the LOD0 sheet) of HOOK_RED"""
    h = k / 2 / sheet
    return dict(part=part, material=material, box=box, uv=uv,
                swatch=dict(sheets=BODY_SHEETS, box=(uv[0] - h, uv[1] - h, uv[0] + h, uv[1] + h), rgba=HOOK_RED))


def _strip(front, rear, lid=True, after_shade=True):
    """a bumper_strip entry as the Beetle '67's: front / rear =
    (stock part, (kit variants), removal row's part) or None; the painted
    strip within 25 cm, from the body (and the lid, `trunk`), the removal copy
    at the paint's median within 15 cm on FM4's open-surface lobe, fading out
    at 25 cm. The kit bumpers replace the stock one, so they take that
    unshaded copy too (kits_lifted); only the stock bumper keeps the shade."""
    parts = ("body", "trunk") if lid else ("body",)
    return dict(slots=tuple(s for s in (front, rear) if s), radius=0.25, full_to=0.15, blend="smooth", parts=parts,
                materials={p: ("body", "body_2") for p in parts}, lobe=True, lift_floor="median",
                after_shade=after_shade, kits_lifted=True)


# The cars (media name -> fix -> entries).  Boxes are FM4 model space (x right, y up, -z front), from scans of every
# port's kit parts; UVs are cells checked in both the LOD0 and the lower-LOD sheet.
TABLE = {
    # a1: the race bumper's tow hook on the BMW roundel's blue quarter (57, 150, 241), opaque; onto the red swatch
    "BMW_Z4sDrive28i_12": {
        "tow_hook": [_hook((0.0234375, 0.19140625), part="bumperFrace", material="matte_colors",
                           box=box(-0.05, 0.05, 0.16, 0.20, -2.15, -1.99))],
    },
    # a1: the race bumper's tow hook on a black cell (0, 0, 0), opaque; onto the red swatch
    "TOY_MRSTomsW123_02": {
        "tow_hook": [_hook((0.34375, 0.08203125), part="bumperFrace", material="matte_colors",
                           box=box(-0.05, 0.05, 0.02, 0.07, -2.12, -1.95)),
                     # LOD1-3's hook is race_kit_red already, over the lower-LOD sheet's see-through texels (the
                     # paint's colour on a car with a livery): onto the same swatch
                     dict(_hook((0.34375, 0.08203125), part="bumperFrace", box=box(-0.05, 0.05, 0.02, 0.07, -2.12,
                                                                                    -1.95)), lods=(1, 2, 3, 4, 5))],
    },
    # a1: the race bumper's tow hook on a grey cell (128, 127, 128), opaque (FM4's own Corvette Grand Sport '10 draws
    # the same hook grey); onto the red swatch
    "CHE_CORVETTEGSC_10": {
        "tow_hook": [_hook((0.78125, 0.0234375), part="bumperFrace", material="matte_colors",
                           box=box(-0.05, 0.05, 0.03, 0.06, -2.39, -2.24))],
    },
    # the race front bumper's tow hook already on race_kit_red, over an opaque dark or grey texel (FM4 draws it that
    # colour, not red): onto the red swatch. The swatch regions: no other body-sheet material's UVs within 8 texels
    # (every model file; the cockpit's body panels; not the undercarriage, the cockpit's interior sheet materials or
    # the tiled carbon); the R8 GT Spyder's only overlap is two black pieces whose UVs span the whole sheet, the
    # Fusion's the far-LOD interior chrome (likewise)
    **{m: {"tow_hook": [_hook(uv, k)]} for m, uv, k in (
        ("AUD_R8Community_10", (0.91015625, 0.01953125), 32), ("AUD_R8GT_11", (0.90625, 0.06640625), 32),
        ("AUD_R8GTSpyder_12", (0.921875, 0.0234375), 32), ("AUD_R8Ultimate_10", (0.91015625, 0.01953125), 32),
        ("BMW_M5GameStop_09", (0.03515625, 0.01953125), 16), ("BMW_M5MicroMania_09", (0.03515625, 0.01953125), 16),
        ("BMW_M5Walmart_09", (0.03515625, 0.01953125), 16), ("BMW_X5_09", (0.34375, 0.16015625), 32),
        ("CHE_MonteCarloSSStockCar_07", (0.5859375, 0.1015625), 32),
        ("FOR_FusionStockCar_07", (0.1875, 0.1015625), 32), ("LR_RangeRover_12", (0.625, 0.14453125), 32),
        ("MIT_LCELancerEvoXGSR_08", (0.6953125, 0.11328125), 32), ("POR_997GT2_08", (0.9296875, 0.125), 32))},
    # panel_dent (GitHub issue 236; FM3's own fault, LOD0 only): the right end of the plate recess's floor on the stock
    # rear bumper. One vertex at (0.301, 0.313) lies 3.8 mm too deep, those round it up to 0.9 mm off, with split normals
    # up to 15 degrees apart; the left end is clean, and the rest of the recess is mirror-symmetric
    "POR_BoxsterS_03": {
        "tow_hook": [_hook((0.1875, 0.1484375), 32)],
        "panel_dent": [dict(part="bumperRa", material="body", axis=2, lods=(0,),
                            box=((0.255, 0.255, 2.07), (0.3165, 0.352, 2.10)))],
    },
    # the race front bumper's red pieces already red (race_kit_red over a see-through texel), but only without a
    # livery: onto the red swatch too (spots found the same way, the hook's own triangles not counted)
    **{m: {"tow_hook": [_hook(uv)]} for m, uv in (
        ("CHE_Cobalt_05", (0.4375, 0.73046875)), ("MIT_LancerEvoXGSRGameStation_08", (0.3515625, 0.56640625)),
        ("NIS_ForzaFairladyZ_03", (0.5, 0.44921875)))},
    # paint_kit (the body colour, Forza Horizon 5's look): the hood and boot-lid pins are
    # matte_colors on a red cell (189, 17, 18), red as the source draws them; onto the paint over a see-through spot.
    # The hood is in the cockpit file too.
    "FER_599XXEvolution_12": {
        "paint_kit": [dict(part=p, material="matte_colors", to="body", box=None, uv=(0.648438, 0.125), cockpit=True)
                      for p in ("hooda", "trunk")],
    },
    # a2: the race bumper's headlamp covers on FH2's orange-red lens texel (148, 36, 0). Yellow lenses as on the FH2
    # Alpine A110: the car's lamp sheets have no yellow texel, so a swatch of our own pixels, the
    # Alpine's lens colour (206, 176, 33, alpha 170), goes into a region no lamp material samples (texels 64-128 x
    # 192-256 of the 1024 sheet; base level and the mips down to one block), and the covers sample its centre.
    "MAS_Tipo61_60": {
        "lamp_cover": [dict(part="bumperFrace", material="detail_glass_clear", box=None, uv=(0.09375, 0.21875),
                            swatch=dict(sheets=("lights_lod0.xds", "lights.xds", "damagelights_lod0.xds",
                                                "damagelights.xds"),
                                        box=(0.0625, 0.1875, 0.125, 0.25), rgba=(206, 176, 33, 170)))],
    },
    # a3: the race wing's end plates and foot plates (misc) on blank white; onto a black cell (0,
    # 0, 0) the stock exhaust tips: chrome over blank white sheet, read as plain bright chrome;
    # medium warm titanium (short of FH2's bronze; a lighter warm grey) on a swatch of our
    # own pixels (190, 186, 178) in a region no body-sheet material samples (texels 1600-1664 x
    # 64-128 of the 2048 sheet, the same UVs on every body sheet; base level and the stored mips)
    "LAM_Huracan_15": {
        "blank_trim": [dict(part="wingrace", material="misc", box=None, uv=(0.0176, 0.0176)),
                       # FM4's
                       # chrome (pixel shader C2296ADC601D1072, chrome_2 the same) samples no body-sheet texel at all,
                       # only its two reflection cubes, so the swatch never showed. The tips move to misc (shader
                       # 74A074E5889D0959: the texel's colour plus the same kind of cube reflection) on the swatch.
                       dict(part="exhaustLa", material="chrome", to="misc", box=None, uv=(0.796875, 0.046875),
                            swatch=dict(sheets=("nodamage_lod0.xds", "nodamage.xds", "damage_lod0.xds", "damage.xds"),
                                        box=(0.78125, 0.03125, 0.8125, 0.0625), rgba=(190, 186, 178, 255))),
                       dict(part="exhaustRa", material="chrome", to="misc", box=None, uv=(0.796875, 0.046875))],
    },
    # a3: the same FH2 wing's end plates on blank white; black cell (8, 8, 8) / (16, 16, 16) [not reported]
    "AUD_R8Plus_13": {
        "blank_trim": [dict(part="wingrace", material="misc", box=None, uv=(0.0176, 0.0176))],
        # the race bumper's tow hook on race_kit_red over an opaque texel: onto the red swatch
        "tow_hook": [_hook((0.90625, 0.06640625))],
    },
    # a6: the RK Sport and race bumpers' arrowhead (emblem, chrome) moved back onto the stock badge's picture. The race
    # bumper's grille meshes sample the same blank cells as the stock bumper's grille (misc, the stock look), so they stay
    "PON_Solstice_06": {
        # LOD0: the emblem (the red centre) is the stock picture's shape moved by (-0.097, -0.381): moved back; its
        # chrome frame's kit UVs match no picture (blank white, 255): onto a silver cell (159, 160, 159). LOD1-4's kit
        # emblem already lies on the lower-LOD sheet's red badge cells (153, 0, 0) and stays.
        "kit_badge": [dict(part=k, stock=s, materials=("emblem",), point={"chrome": (0.9766, 0.4766)}, box=b, lods=(0,))
                      for k, s, b in (("bumperFb", "bumperFa", box(-0.04, 0.04, 0.33, 0.48, -2.02, -1.88)),
                                      ("bumperFrace", "bumperFa", box(-0.04, 0.04, 0.33, 0.48, -2.02, -1.88)),
                                      ("bumperRb", "bumperRa", box(-0.03, 0.03, 0.64, 0.72, 1.90, 2.03)))],
        # the race bumper's tow hook red over a see-through texel, but only without a livery: onto the red swatch
        "tow_hook": [_hook((0.546875, 0.53515625))],
        # the RK Sport rear bumper's lower panel and mesh (matte_colors, FM3's light grey cell (109, 107,
        # 101), which the stock rear bumper's panel shares): black for this bumper only (RK Sport's own
        # photo shows a black insert): every one of its matte_colors triangles (the panel's geometry is
        # the stock one's, so not only the kit's own) onto a black swatch of our own pixels (18, 18, 18)
        # in a region no other body-sheet piece samples (texels 896-928 x 1080-1112 of the 2048 sheets)
        "blank_trim": [dict(part="bumperRb", material="matte_colors", box=None, whole=True,
                            uv=(0.4453125, 0.53515625),
                            swatch=dict(sheets=BODY_SHEETS, box=(0.4375, 0.52734375, 0.453125, 0.54296875),
                                        rgba=(18, 18, 18, 255)))],
        # the RK Sport rear bumper is a dual-exhaust filler, but the car (FM3's too) has one
        # tip, exhaustRa, on the right: the left opening stays empty. A mirror copy of the
        # tip, every LOD it has, as part of the RK Sport bumper only (the bumper's geometry
        # round the two openings is mirror-symmetric: every LOD0 vertex within 3 mm)
        "mirror_part": [dict(part="exhaustRa", into="bumperRb"),
                        # and the exhaust pipe in front of the tip, which is part
                        # of the underside model (undercarriagea: the pipe from the
                        # silencer back to the tip, centroids x 0.2-0.4, z 1.4-1.6)
                        dict(part="undercarriagea", into="bumperRb", box=box(0.15, 0.45, 0.0, 0.30, 1.35, 1.65))],
    },
    # a3: the street rear bumper's diffuser strip (misc) on blank white; black cell (13, 12, 13) [not reported]
    "BMW_M135i_13": {
        "blank_trim": [dict(part="bumperRb", material="misc", box=box(-0.65, 0.65, 0.19, 0.24, 1.99, 2.15),
                            uv=(0.3418, 0.0176))],
    },
    # a3: the race bumper's lower lip (black) on blank white; black cell (0, 0, 0) / (13, 13, 13) [not reported]
    "ALF_ZagatoTZ3Stradale_12": {
        "blank_trim": [dict(part="bumperFrace", material="black", box=box(-0.78, 0.78, -0.03, 0.07, -2.01, -1.65),
                            uv=(0.0527, 0.0449))],
    },
    # a3: the race bumper's lip ends (plastic2) on blank white; black cell (2, 4, 2) / (0, 2, 0) [not reported]
    "DOD_ViperSRT10ACRX_12": {
        "blank_trim": [dict(part="bumperFrace", material="plastic2", box=box(-0.92, 0.92, -0.01, 0.03, -1.73, -1.70),
                            uv=(0.8926, 0.0176))],
        # the race bumper's tow hook on race_kit_red over an opaque texel: onto the red swatch
        "tow_hook": [_hook((0.6484375, 0.0546875))],
    },
    # a3: the street front bumper's lower lip (black) on blank white; black cell (0, 0, 0) [not reported]
    "CHE_CorvetteStingray_14": {
        "blank_trim": [dict(part="bumperFb", material="black", box=box(-0.90, 0.90, -0.02, 0.08, -2.36, -1.73),
                            uv=(0.0176, 0.0176))],
        # the race bumper's red pieces red over a see-through texel, but only without a livery: onto the red swatch
        "tow_hook": [_hook((0.52734375, 0.2109375))],
    },
    # a3: the race bumper's side grilles (misc) on blank white; black cell (21, 21, 21) [not reported]
    "POR_Cayenne_09": {
        "blank_trim": [dict(part="bumperFrace", material="misc", box=box(-0.82, 0.82, 0.13, 0.23, -2.15, -2.05),
                            uv=(0.8535, 0.0566)),
                       # the Gemballa rear bumper's exhaust tips: chrome on a near-white texel (236, 235,
                       # 236) drew white; FM4's own exhaust tips' chrome texels have a median of 176: a
                       # swatch of our own pixels in a region no body-sheet material samples (texels
                       # 1312-1376 x 1568-1632 of the 2048 sheets, the same UVs on every body sheet)
                       dict(part="bumperRb", material="chrome", box=box(-0.85, 0.85, 0.15, 0.43, 2.17, 2.43),
                            uv=(0.65625, 0.78125),
                            swatch=dict(sheets=("nodamage_lod0.xds", "nodamage.xds", "damage_lod0.xds", "damage.xds"),
                                        box=(0.640625, 0.765625, 0.671875, 0.796875), rgba=(176, 176, 176, 255)))]
        # GitHub issue 166 (FM3's own fault): an amber side-marker lamp behind each front wheel arch's leading edge,
        # in every front bumper (a, b, c, d, race) at every LOD. Its lens, a 4 x 6 cm quad at x +-0.91..0.96,
        # y 0.47-0.54, z -1.73..-1.66, faces back and down (normal (0, -0.75, 0.66)) into the wheel arch, framed by
        # the bumper's black return; a closed textured_reflector box sits behind it, and the bumper's skin covers it
        # from the side, so only the arch shows it, lit amber above the tyre. The lens (detail_glass_amber at LOD0,
        # reflector on bumperFc's LOD0 and on every bumper's LOD1-5, 2 triangles a side) goes to the frame's
        # material, black, on the opaque black cell above (21, 21, 21) / (24, 20, 24): a black plate that closes the
        # box like the arch return round it
        + [dict(part=p, material=m, to="black", box=box(-0.97, 0.97, 0.47, 0.54, -1.74, -1.66), whole=True,
                uv=(0.8535, 0.0566))
           for p in ("bumperFa", "bumperFb", "bumperFc", "bumperFd", "bumperFrace")
           for m in ("detail_glass_amber", "reflector")],
    },
    # a4: the race bumper and the race wing's mounts on the paint material over dark
    # opaque texels ((0, 0, 0), (63, 63, 63)); the car's stripe tint turned them white.
    # c: the stock bumpers' baked shade. bumper_strip as the Beetle's: the removal rows
    # name BumperFb (2) / BumperRb (29), parts the model lacks; the race front bumper
    # replaces the stock one and takes the unshaded strip too (). No lid part.
    "VW_Type2_63": {
        "stripe_kit": [dict(part="bumperFrace", material="body", to="plastic2"),
                       dict(part="wingrace", material="body", to="plastic2")],
        "bumper_shade": [dict(bumpers=("bumperFa", "bumperRa"), radius=0.06)],
        "bumper_strip": [_strip(("bumperFa", ("bumperFrace",), "bumperFb"), ("bumperRa", (), "bumperRb"), lid=False)],
    },
    # a5: the race wing (216-triangle FH1 wing) on the paint material over a see-through corner texel (body colour);
    # plastic2 on a black cell (0, 0, 0), as the same wing draws on the Beetle. c: the stock bumpers'
    # baked shade; bumper_strip as the Beetle's, with the boot lid (trunk, c00 0.67 within 5 cm of the rear bumper
    # against 0.78-0.81 beyond); removal rows BumperFz (26) / BumperRz (53).
    "AUS_MiniCooperS_65": {
        "paint_wing": [dict(part="wingrace", material="body", to="plastic2", uv=(0.0801, 0.0176))],
        "bumper_shade": [dict(bumpers=("bumperFa", "bumperRa"), radius=0.06)],
        "bumper_strip": [_strip(("bumperFa", ("bumperFrace",), "bumperFz"), ("bumperRa", (), "bumperRz"))],
    },
    # c: the stock bumpers' baked shade. bumper_shade lifts it in place (6 cm); bumper_strip moves the
    # painted strip within 25 cm of each bumper, from the body and the engine lid (trunk), into the
    # bumper parts: front BumperFa / BumperFRace with BumperFz (the removal row, PartsString 26), rear
    # BumperRa with BumperRz (53). FH1's shade: body c00 0.44-0.54 within 10 cm of the rear bumper, 0.75
    # at 15-20 cm, the body's 0.80 from 22 cm; the lid's lower edge 0.56-0.67 at 15-18 cm, 0.79 from 25
    # cm. The strip runs after the 6 cm lift (after_shade), so the fitted car keeps today's look; the
    # removal copies' ambient goes to FM4's open-surface lobe for their normal at the paint's median
    # within 15 cm (the bumper also bends Horizon's L1 terms off the normal), fading to their own at 25
    # cm (no step at the edge: the first 15 cm strip, lifted whole to the median, left the body and lid
    # just outside it as darker smudges). Copies from the lid keep the lid's damage words (FM4 dents a
    # vertex by its model-space word x a car-wide lattice: they dent with the lid). The parts' boxes
    # grow symmetric about their offset: FM4 scales a part by max(|min|, |max|), and the first trial's
    # rear boxes, grown on the min side only, drew the rear bumper and its strip x1.165 (the holes).
    "VW_BEETLE_68": {
        "bumper_shade": [dict(bumpers=("bumperFa", "bumperRa"), radius=0.06)],
        "bumper_strip": [_strip(("bumperFa", ("bumperFrace",), "bumperFz"), ("bumperRa", (), "bumperRz"))],
    },
    # c: bumper_shade was a trial only (the rear, 6 cm), never in the registry.
    # bumper_strip as the Beetle's, front and rear, with the engine lid, on the car as it was (no lift first): body c00
    # 0.50 at the rear bumper, 0.65-0.76 out to 22 cm, and 0.51-0.61 within 8 cm of the front bumper, against the
    # paint's 0.81. Kit variants (unshaded strip, as the removal rows): BumperFb (street, 2), BumperFRace, BumperRb
    # (29); removal rows BumperFz (26) / BumperRz (53).
    "REN_AlpineA110_73": {
        "bumper_shade": [dict(bumpers=("bumperRa",), radius=0.06)],
        "bumper_strip": [_strip(("bumperFa", ("bumperFb", "bumperFrace"), "bumperFz"),
                                ("bumperRa", ("bumperRb",), "bumperRz"), after_shade=False)],
    },
    # a7: FM3's blotchy baked shade on the RMR front bumper's panels, pulled 85 % toward the
    # panel's median (stronger than the first trial's 60 %)
    "PON_GTO_04": {
        "kit_shade": [dict(part="bumperFl", material="body", pull=0.85)],
        # the race bumper's tow hook red over a see-through texel, but only without a livery: onto the red swatch
        "tow_hook": [_hook((0.328125, 0.1015625))],
    },
    # paint_kit: the street front bumper's four Cibie lamp covers are body_2 over see-through texels (white, alpha 0)
    # at every LOD, so they take the body colour; the real covers (and Forza Horizon 5's) are white with the black
    # Cibie picture, which is a separate cut-out `badge` quad over each cover and stays as it is. The car's body
    # sheets have no opaque white cell at the same UV in both sizes, so a swatch of our own pixels, a warm white
    # (230, 228, 224), goes into a region no body-sheet material samples (texels 416-480 x 1696-1760 of the 2048
    # sheet, the same UVs on every body sheet; base level and the stored mips), and the covers sample its centre on
    # misc, the material FM4's own cars use most for opaque white trim after chrome and emblems (81 cars).
    # The box ends at z -2.105: the covers' faces lie at z <= -2.106 at every LOD; the bumper's black brackets
    # (body_2 over opaque texels, drawn black) at z >= -2.104.
    # c (GitHub issue 103): bumper_strip as the Beetle's, with the boot lid; FH2's removal rows name part string 0
    # (none in FM4), so the registry's kit_parts gives them FM4's BumperFz (26) / BumperRz (53). Kit variants (unshaded
    # strip, as the removal rows): BumperFb (the Cibie street bumper, 2), BumperFRace; BumperFc has no row. The front
    # strip reaches 40 cm, whole within 30 (of the apron under the
    # grille: FH2's shade there, c00 0.42-0.60 against the paint's 0.76, lies 15-30 cm from the stock bumper, past the
    # 25 cm strip; the bumper sits high on this car).
    "FOR_Capri_74": {
        "paint_kit": [dict(part="bumperFb", material="body_2", to="misc", uv=(0.21875, 0.84375),
                           box=((-0.48, 0.12, -2.14), (0.48, 0.53, -2.105)),
                           swatch=dict(sheets=("nodamage_lod0.xds", "nodamage.xds", "damage_lod0.xds", "damage.xds"),
                                       box=(0.203125, 0.828125, 0.234375, 0.859375), rgba=(230, 228, 224, 255)))],
        "bumper_strip": [dict(_strip(("bumperFa", ("bumperFb", "bumperFrace"), "bumperFz"),
                                     ("bumperRa", (), "bumperRz"), after_shade=False),
                              slot_radius={"bumperFz": (0.40, 0.30)})],
    },
    # stripe_kit: the engine-cover stripe is stripe_badge (FM4 draws its opaque texels in the stripe colour), and so
    # are the three Y emblems on it, whose texels are Italian-flag green, white and red (sheet texels 1190-1385 x
    # 840-900 of the 2048 sheet): the Y triangles (picked by their UVs: 40 at LOD0, 24 / 12 / 8 / 8 at LOD1-4) to
    # badge, which draws the texels' own colours; the stripe keeps stripe_badge
    "LAM_GallardoLP570Spyder_12": {
        "stripe_kit": [dict(part="trunk", material="stripe_badge", to="badge", box=None,
                            uvbox=(0.575, 0.395, 0.690, 0.455))],
    },
}


# ----------------------------------------------------------------------------------------------
# selections

def stock_of(part):
    p = part.lower()
    for pre, st in (("bumperframe", None), ("bumperf", "bumperFa"), ("bumperr", "bumperRa"), ("wing", "winga"),
                    ("skirtl", "skirtLa"), ("skirtr", "skirtRa"), ("hood", "hooda")):
        if p.startswith(pre):
            return None if st is None or p == st.lower() else st
    return None


def _key(view, t):
    P = view.vp.pos
    return tuple(sorted((round(P[i][0] * WELD), round(P[i][1] * WELD), round(P[i][2] * WELD)) for i in view.tris[t]))


def _inside(p, b):
    return b is None or all(b[0][k] <= p[k] <= b[1][k] for k in range(3))


def kit_tris(e, part, material, lod, bx=None, stock=None, kit_only=True):
    """[(SubView, [triangle ids])] of part/material at one LOD: the triangles its stock part doesn't share (kit_only),
    centroid in the box."""
    stock = stock or stock_of(part)
    shared = set()
    if stock and kit_only:
        for sv in e.subs(stock, [material], [lod]):
            shared.update(_key(sv, t) for t in sv.ids())
    out = []
    for v in e.subs(part, [material], [lod]):
        tids = [t for t in v.ids() if _key(v, t) not in shared and _inside(v.centroid(t), bx)]
        if tids:
            out.append((v, tids))
    return out


def uv_tris(view, tids, uvbox):
    """the triangles of tids whose three UV0s lie in uvbox (u0, v0, u1, v1)"""
    uv = _uvs(view, _verts(view, tids))
    return [t for t in tids if all(uvbox[0] <= uv[i][0] <= uvbox[2] and uvbox[1] <= uv[i][1] <= uvbox[3]
                                   for i in view.tris[t])]


def _verts(view, tids):
    return sorted({i for t in tids for i in view.tris[t]})


# ----------------------------------------------------------------------------------------------
# operations

def op_material(e, sels, new, counts, what):
    for v, tids in sels:
        e.move_tris(v, tids, new)
        counts[f"{e.name}: {what}: {v.part.name}/{v.material} LOD{v.lod} -> {new}: triangles"] += len(tids)


def _with_uv(sub, a, b, c, d):
    """the subsection's UV0 transform set (u = a + raw * b, v = c + raw * d); UV1's kept"""
    sub.uvx = struct.pack(">4f", a, b, c, d) + sub.uvx[16:]


def op_uv(e, sels, uv, counts, what, material=None):
    """The triangles moved to a new subsection (the same material, or `material`) whose UV0 transform is one point,
    scale 0 (as hzcar's part_uv): every vertex samples that texel; no vertex bytes change, and the vertices other
    triangles share keep their UVs there."""
    for v, tids in sels:
        dst = e.move_tris(v, tids, material or v.material)
        _with_uv(dst.sub, uv[0], 0.0, uv[1], 0.0)
        counts[f"{e.name}: {what}: {v.part.name}/{v.material} LOD{v.lod}"
               f"{' -> ' + material if material else ''}: triangles onto ({uv[0]}, {uv[1]})"] += len(tids)


def _uvs(view, idx):
    tr = struct.unpack(">8f", view.sub.uvx)
    out = {}
    for i in idx:
        ru, rv = struct.unpack_from(">2H", view.vp.data, i * 32 + 8)
        out[i] = (tr[0] + ru / 65535.0 * tr[1], tr[2] + rv / 65535.0 * tr[3])
    return out


def op_badge(e, entry, counts, what):
    """The kit badge's triangles moved to a new subsection of the same material whose UV0 transform is the old one
    shifted by the offset between the kit badge's and the stock badge's UV boxes (sizes must agree)."""
    for lod in [x for x in e.lods(entry["part"]) if x in entry.get("lods", range(6))]:
        for m in entry["materials"]:
            # every kit triangle in the box: the race bumper's badge has triangles in the stock badge's places but
            # with the kit's off-picture UVs
            sels = kit_tris(e, entry["part"], m, lod, entry["box"], stock=entry["stock"], kit_only=False)
            st = []
            for sv in e.subs(entry["stock"], [m], [lod]):
                tids = [t for t in sv.ids() if _inside(sv.centroid(t), entry["box"])]
                st += list(_uvs(sv, _verts(sv, tids)).values())
            if not sels:
                continue
            if not st:
                raise CarbinError(f"{e.name}: {what}: no stock {entry['stock']}/{m} badge at LOD{lod}")
            slo = [min(p[k] for p in st) for k in (0, 1)]
            shi = [max(p[k] for p in st) for k in (0, 1)]
            for v, tids in sels:
                uv = _uvs(v, _verts(v, tids))
                klo = [min(p[k] for p in uv.values()) for k in (0, 1)]
                khi = [max(p[k] for p in uv.values()) for k in (0, 1)]
                for k in (0, 1):
                    ks, ss = khi[k] - klo[k], shi[k] - slo[k]
                    if abs(ks - ss) > max(0.004, 0.1 * ss):
                        raise CarbinError(f"{e.name}: {what}: {v.part.name}/{m} LOD{lod}: the kit badge's UV size "
                                          f"{ks:.4f} is not the stock one's {ss:.4f}")
                d = (slo[0] - klo[0], slo[1] - klo[1])
                tr = struct.unpack(">8f", v.sub.uvx)
                dst = e.move_tris(v, tids, v.material)
                _with_uv(dst.sub, tr[0] + d[0], tr[1], tr[2] + d[1], tr[3])
                counts[f"{e.name}: {what}: {v.part.name}/{m} LOD{lod}: UVs moved by ({d[0]:+.4f}, {d[1]:+.4f})"] += \
                    len(tids)


def _scale_sh(vp, i, k):
    sh = struct.unpack_from(">4h", vp.data, i * 32 + 24)
    struct.pack_into(">4h", vp.data, i * 32 + 24, *(max(-32767, min(32767, int(round(c * k)))) for c in sh))
    vp.turned = True


def _c00(vp, i):
    return struct.unpack_from(">h", vp.data, i * 32 + 24)[0] / 32767.0


def op_kit_shade(e, entry, counts, what):
    for lod in e.lods(entry["part"]):
        for v, tids in kit_tris(e, entry["part"], entry["material"], lod):
            idx = _verts(v, tids)
            cs = sorted(_c00(v.vp, i) for i in idx)
            med = cs[len(cs) // 2]
            n = 0
            for i in idx:
                c = _c00(v.vp, i)
                if 0.02 < c < med:
                    _scale_sh(v.vp, i, (c + entry["pull"] * (med - c)) / c)
                    n += 1
            counts[f"{e.name}: {what}: {v.part.name}/{v.material} LOD{lod}: vertices lifted toward c00 {med:.3f}"] += n


class _NativeGrid:
    """_grid's points in fm4native (car_native): _nearest asks the C, the same distances."""
    __slots__ = ("L", "h")

    def __init__(self, L, points, cell):
        import array
        import ctypes
        flat = array.array("d", [x for p in points for x in p] or [0.0])
        self.L = L
        self.h = L.fm4cars_grid_new(ctypes.c_void_p(flat.buffer_info()[0]), len(points), cell)
        if not self.h:
            raise MemoryError("fm4cars_grid_new")

    def __del__(self):
        if getattr(self, "h", 0):
            self.L.fm4cars_grid_free(self.h)
            self.h = 0


class _NativeValueGrid(_NativeGrid):
    """(point, value) pairs in fm4native: op_bumper_strip's local_ref median in C."""
    __slots__ = ()

    def __init__(self, L, pairs, cell):
        import array
        import ctypes
        flat = array.array("d", [x for p, _ in pairs for x in p] or [0.0])
        vals = array.array("d", [v for _, v in pairs] or [0.0])
        self.L = L
        self.h = L.fm4cars_vgrid_new(ctypes.c_void_p(flat.buffer_info()[0]), ctypes.c_void_p(vals.buffer_info()[0]),
                                     len(pairs), cell)
        if not self.h:
            raise MemoryError("fm4cars_vgrid_new")

    def median(self, p, lim):
        import ctypes
        found = ctypes.c_int64(0)
        v = self.L.fm4cars_vgrid_median(self.h, p[0], p[1], p[2], lim, ctypes.addressof(found))
        return v if found.value else None


def _grid(points, cell):
    L = car_native.lib()
    if L is not None:
        return _NativeGrid(L, points, cell)
    g = {}
    for p in points:
        g.setdefault((math.floor(p[0] / cell), math.floor(p[1] / cell), math.floor(p[2] / cell)), []).append(p)
    return g


def _nearest(g, cell, p, r):
    if isinstance(g, _NativeGrid):
        return g.L.fm4cars_grid_nearest(g.h, p[0], p[1], p[2], r)
    cx, cy, cz = math.floor(p[0] / cell), math.floor(p[1] / cell), math.floor(p[2] / cell)
    best = r * r
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for dz in (-1, 0, 1):
                for q in g.get((cx + dx, cy + dy, cz + dz), ()):
                    d = (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2
                    if d < best:
                        best = d
    return math.sqrt(best)


def _part_points(e, name, lods):
    pts = []
    for v in e.subs(name, None, lods):
        for t in v.ids():
            for i in v.tris[t]:
                pts.append(v.vp.pos[i])
    return pts


def op_bumper_shade(files, entry, counts, what):
    """files: {"lod0": ModelEdit, "lod": ModelEdit, "cockpit": ModelEdit or None}."""
    r = entry["radius"]
    bumps = {0: [], 1: []}
    for b in entry["bumpers"]:
        bumps[0] += _part_points(files["lod0"], b, [0])
        bumps[1] += _part_points(files["lod"], b, [1, 2, 3, 4, 5])
    if not bumps[0] or not bumps[1]:
        raise CarbinError(f"{what}: bumper {entry['bumpers']} missing")
    grids = {k: _grid(p, r) for k, p in bumps.items()}
    boxes = {k: ([min(q[j] for q in p) - r for j in range(3)], [max(q[j] for q in p) + r for j in range(3)])
             for k, p in bumps.items()}
    # the body's median ambient (paint vertices of the always-drawn parts, LOD0 file)
    e0 = files["lod0"]
    paint = []
    for pi, p in enumerate(e0.c.model.parts):
        if KIT_RE.match(p.name) and not p.name.lower().startswith(("bumperframe", "hooda")):
            continue
        for v in e0.subs(p.name, ["body"], [0]):
            paint += [_c00(v.vp, i) for i in _verts(v, v.ids())]
    paint.sort()
    target = paint[len(paint) // 2] * entry.get("ratio", FM4_REMOVABLE_RATIO)
    only = entry.get("parts")                         # lift only these parts (default: every always-drawn part)
    for tag, e in files.items():
        if e is None:
            continue
        for p in e.c.model.parts:
            ln = p.name.lower()
            if KIT_RE.match(ln) and not ln.startswith(("bumperframe", "hooda")):
                continue
            if only is not None and p.name not in only:
                continue
            if tag == "cockpit" and ln != "hooda":
                continue
            for lod0 in (True, False):
                if lod0 and not any(s.lod == 0 for s in p.subs):
                    continue
                if not lod0 and not any(s.lod > 0 for s in p.subs):
                    continue
                k = 0 if lod0 else 1
                views = e.subs(p.name, PANEL_MATERIALS, [0] if lod0 else [1, 2, 3, 4, 5])
                if not views:
                    continue
                vp = views[0].vp
                lo, hi = boxes[k]
                used = sorted({i for v in views for t in v.ids() for i in v.tris[t]})
                n = 0
                for i in used:
                    q = vp.pos[i]
                    if not all(lo[j] <= q[j] <= hi[j] for j in range(3)):
                        continue
                    d = _nearest(grids[k], r, q, r)
                    if d >= r:
                        continue
                    c = _c00(vp, i)
                    if c <= 0.02 or c >= target:
                        continue
                    w = 1.0 - d / r
                    _scale_sh(vp, i, (c + w * (target - c)) / c)
                    n += 1
                if n:
                    counts[f"{e.name}: {what}: {p.name} {'LOD0' if lod0 else 'LOD1-5'}: vertices lifted "
                           f"(target c00 {target:.3f})"] += n


STRIP_REF_BAND = 0.08          # bumper_strip: the reference ring just outside the strip (m)
STRIP_REF_NEAR = 0.30          # its vertices within this distance of a strip vertex give the local level
DAMAGE_STILL = b"\x00\x00\x03\xff"   # a damage word that does not deform (the strip's vertices on a bumper)


def _part(c, name):
    for p in c.model.parts:
        if p.name == name:
            return p
    return None


def _grow_box(p, pts):
    """The part's box grown to hold points (model space).  Positions are stored as a direction x length / |max|, so
    when |max| grows every stored length is re-encoded (the part's own vertices move by under 0.02 mm)."""
    f = list(p.floats())
    off, mn, mx = f[0:3], f[3:6], f[6:9]
    hm = math.sqrt(sum(x * x for x in mx))
    nmn, nmx = list(mn), list(mx)
    for q in pts:
        for k in range(3):
            d = q[k] - off[k]
            nmn[k] = min(nmn[k], d - 1e-4)
            nmx[k] = max(nmx[k], d + 1e-4)
    need = max([math.sqrt(sum((q[k] - off[k]) ** 2 for k in range(3))) for q in pts] + [0.0]) * 1.001
    nhm = math.sqrt(sum(x * x for x in nmx))
    if nhm < need:
        nmx = [x * need / nhm for x in nmx]
        nhm = need
    if nhm <= hm + 1e-9 and nmn == mn:
        return False
    for pool in (p.pool_lod0, p.pool_lod):
        if not pool.count:
            continue
        b = bytearray(pool.data)
        for i in range(pool.count):
            o = i * pool.stride + 6
            v = struct.unpack_from(">h", b, o)[0]
            struct.pack_into(">h", b, o, max(-32767, min(32767, int(round(v * hm / nhm)))))
        pool.data = bytes(b)
    p.xform = struct.pack(">9f", *off, *nmn, *nmx)
    return True


def _smoothstep(t):
    t = max(0.0, min(1.0, t))
    return t * t * (3 - 2 * t)


def _radius_check(p, name, what):
    """FM4 scales a part by its bounding radius max(|box min|, |box max|) (the paint shader's per-part c144.w), while
    the positions are encoded against |box max|: a part whose |box min| exceeds |box max| draws scaled about its
    centre. Raises if this part would."""
    f = p.floats()
    rmin = math.sqrt(sum(x * x for x in f[3:6]))
    rmax = math.sqrt(sum(x * x for x in f[6:9]))
    if rmin > rmax * (1 + 1e-6):
        raise CarbinError(f"{name}: {what}: {p.name} would draw scaled by {rmin / rmax:.5f} (|box min| {rmin:.4f} > "
                          f"|box max| {rmax:.4f})")


def _grow_box_symmetric(p, pts):
    """The part's box grown to hold points, symmetric about the part's offset as FM4's own parts' boxes are (min = -max
    on every axis), so FM4's bounding radius max(|min|, |max|) stays the encoding radius |max|. Stored positions are a
    direction x length / radius: when the radius grows every stored length is re-encoded (the part's own vertices move
    by under 0.02 mm). Returns whether the box changed."""
    f = list(p.floats())
    off, mn, mx = f[0:3], f[3:6], f[6:9]
    old_r = math.sqrt(sum(x * x for x in mx))
    ext = [max(abs(mn[k]), abs(mx[k]), max([abs(q[k] - off[k]) + 1e-4 for q in pts] + [0.0])) for k in range(3)]
    need = max([math.sqrt(sum((q[k] - off[k]) ** 2 for k in range(3))) for q in pts] + [0.0]) * 1.001
    r = math.sqrt(sum(x * x for x in ext))
    if r < need:
        ext = [x * need / r for x in ext]
        r = need
    nmn, nmx = [-x for x in ext], list(ext)
    if nmn == mn and nmx == mx:
        return False
    if abs(r - old_r) > 1e-9:
        for pool in (p.pool_lod0, p.pool_lod):
            if not pool.count:
                continue
            b = bytearray(pool.data)
            for i in range(pool.count):
                o = i * pool.stride + 6
                v = struct.unpack_from(">h", b, o)[0]
                struct.pack_into(">h", b, o, max(-32767, min(32767, int(round(v * old_r / r)))))
            pool.data = bytes(b)
    p.xform = struct.pack(">9f", *off, *nmn, *nmx)
    return True


def op_mirror_part(c, name, lods, entry, counts, what):
    """A mirror copy (x -> -x) of a part's triangles, every LOD of `lods` it has, added to another part as new
    subsections (each a copy of its source subsection's fields: material, UV transform, flags), so it draws only when
    that part does. The mirror flips each triangle's winding, so every copy is written in the reverse order; normals
    and tangents are mirrored, ambient (SH) and UVs copied; every new vertex gets the damage word the target part's
    own vertices use most. Checked: the target gains exactly the source's triangles per material / LOD, nothing else
    changes, and every copy faces the mirror of its source's way (its winding against its vertex normals)."""
    src, dst = entry["part"], entry["into"]
    e0 = carcut.ModelEdit(c, name)
    if not any(lod in lods for lod in e0.lods(src)):
        return
    if _part(c, dst) is None:
        raise CarbinError(f"{name}: {what}: no {dst}")
    bx = entry.get("box")                             # only the source triangles whose centroid lies in it

    def chosen(v):
        return [t for t in v.ids() if _inside(v.centroid(t), bx)]
    pts = [(-q[0], q[1], q[2]) for v in e0.subs(src, None, lods) for t in chosen(v) for q in v.points(t)]
    if not pts:
        return
    if _grow_box_symmetric(_part(c, dst), pts):
        counts[f"{name}: {what}: {dst} box grown (symmetric about its centre) to hold the copy"] += 1
    tri_before = carcut.triangle_count(c)
    e = carcut.ModelEdit(c, name)
    want = Counter(tri_before)

    def facing(a, b, cc, ns):
        ux, uy, uz = (b[k] - a[k] for k in range(3))
        vx, vy, vz = (cc[k] - a[k] for k in range(3))
        g = (uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx)
        m = [sum(n[k] for n in ns) for k in range(3)]
        return (g[0] * m[0] + g[1] * m[1] + g[2] * m[2]) >= 0

    for lod in [x for x in e.lods(src) if x in lods]:
        dviews = e.subs(dst, None, [lod])
        if not dviews:
            raise CarbinError(f"{name}: {what}: {dst} has no LOD{lod}")
        like = dviews[0]
        dword = None
        if like.vp.aux is not None:
            st = like.vp.aux_stride
            words = Counter(bytes(like.vp.aux[i * st:(i + 1) * st]) for i in range(like.vp.n))
            dword = words.most_common(1)[0][0] if words else bytes(st)
        for sv in e.subs(src, None, [lod]):
            nv = e.new_sub(like, sv.material)
            s0 = sv.sub
            nv.sub.head5, nv.sub.uvx, nv.sub.raw36 = s0.head5, s0.uvx, s0.raw36
            nv.sub.raw24, nv.sub.raw32, nv.sub.tail4 = s0.raw24, s0.raw32, s0.tail4
            sp = sv.vp
            made = {}
            mirrored_n = {}
            k = 0
            for t in chosen(sv):
                tri = []
                for i in sv.tris[t]:
                    if i not in made:
                        p = sp.pos[i]
                        n, tg = sp.frame(i)
                        mn = (-n[0], n[1], n[2])
                        made[i] = like.vp.add((-p[0], p[1], p[2]), mn, bytes(sp.data[i * 32 + 8:i * 32 + 16]),
                                              t=(-tg[0], tg[1], tg[2]),
                                              sh=bytes(sp.data[i * 32 + 24:i * 32 + 32]), dmg=dword)
                        mirrored_n[i] = mn
                    tri.append(i)
                a, b, cc = tri
                s_src = facing(sp.pos[a], sp.pos[b], sp.pos[cc], [sp.frame(x)[0] for x in tri])
                ma, mb, mc = ((-sp.pos[x][0], sp.pos[x][1], sp.pos[x][2]) for x in (a, cc, b))
                if facing(ma, mb, mc, [mirrored_n[x] for x in (a, cc, b)]) != s_src:
                    raise CarbinError(f"{name}: {what}: a mirrored triangle of {src} faces the wrong way")
                nv.add_tri(made[a], made[cc], made[b])
                k += 1
            want[(dst, sv.material, lod)] += k
            counts[f"{name}: {what}: {src}/{sv.material} LOD{lod} mirrored into {dst}: triangles"] += k
    e.commit(counts)
    got = carcut.triangle_count(c)
    bad = {x: (want.get(x, 0), got.get(x, 0)) for x in set(want) | set(got) if want.get(x, 0) != got.get(x, 0)}
    if bad:
        raise CarbinError(f"{name}: {what}: the geometry check failed (part, material, LOD: wanted, got): "
                          f"{sorted(bad.items())[:6]}")
    _radius_check(_part(c, dst), name, what)


def op_panel_dent(e, entry, counts, what):
    """The vertices of entry["box"] on one part / material that face along `axis` (0 x, 1 y, 2 z: normal cosine 0.9 or
    more), set back on the surface of the part's own other side, mirrored (x -> -x): the position along the axis, the
    normal and the baked ambient come from the mirrored triangle at the vertex's place seen along the axis; the other
    two coordinates, the UVs, the tangent (squared to the new normal), the damage word and every index buffer stay.
    Vertices already there (0.1 mm, 0.3 degrees) are not touched. Raises when the other side has no surface there or
    the two are more than `limit` (m) apart."""
    ax, cos = entry.get("axis", 2), 0.9
    a0, a1 = [k for k in range(3) if k != ax]
    limit = entry.get("limit", 0.006)

    def facing(vp, i, s):
        return s * vp.frame(i)[0][ax] >= cos

    side = entry.get("side", 1)                       # the way the surface faces along the axis
    for lod in [x for x in e.lods(entry["part"]) if x in entry.get("lods", range(6))]:
        views = e.subs(entry["part"], [entry["material"]], [lod])
        bx = entry["box"]
        pad = 0.05                                    # the reference triangles: the mirrored box, wider
        rb = ((-bx[1][0] - pad, bx[0][1] - pad, bx[0][2] - pad), (-bx[0][0] + pad, bx[1][1] + pad, bx[1][2] + pad))
        ref = []
        for v in views:
            for t in v.ids():
                if _inside(v.centroid(t), rb) and all(facing(v.vp, i, side) for i in v.tris[t]):
                    ref.append((v.vp, [((-v.vp.pos[i][0],) + tuple(v.vp.pos[i][1:]), i) for i in v.tris[t]]))
        todo = OrderedDict()                          # the pool is the part's: a vertex shared by two views once
        for v in views:
            for i in _verts(v, v.ids()):
                if _inside(v.vp.pos[i], bx) and facing(v.vp, i, side):
                    todo.setdefault(i, v.vp)
        others = {i for p in e.subs(entry["part"], None, [x for x in range(6) if (x == 0) == (lod == 0)])
                  if p not in views for i in _verts(p, p.ids())}
        if others & set(todo):
            raise CarbinError(f"{e.name}: {what}: {entry['part']} LOD{lod}: the patch shares vertices with another "
                              f"material or LOD")
        moves = []
        for i, vp in todo.items():
            p = vp.pos[i]
            best = None
            for rvp, tri in ref:
                (a, ia), (b, ib), (c, ic) = tri
                d = (b[a0] - a[a0]) * (c[a1] - a[a1]) - (c[a0] - a[a0]) * (b[a1] - a[a1])
                if abs(d) < 1e-12:
                    continue
                wb = ((p[a0] - a[a0]) * (c[a1] - a[a1]) - (c[a0] - a[a0]) * (p[a1] - a[a1])) / d
                wc = ((b[a0] - a[a0]) * (p[a1] - a[a1]) - (p[a0] - a[a0]) * (b[a1] - a[a1])) / d
                w = (1.0 - wb - wc, wb, wc)
                if best is None or min(w) > min(best[0]):
                    best = (w, rvp, tri)
            if best is None or min(best[0]) < -0.02:
                raise CarbinError(f"{e.name}: {what}: {entry['part']} LOD{lod}: no surface on the other side at {p}")
            w, rvp, tri = best
            z = sum(k * q[ax] for k, (q, _) in zip(w, tri))
            fr = [rvp.frame(j)[0] for _, j in tri]
            n = [sum(k * f[c] for k, f in zip(w, fr)) for c in range(3)]
            ln = math.sqrt(sum(x * x for x in n))
            n = (-n[0] / ln, n[1] / ln, n[2] / ln)
            sh = [struct.unpack_from(">4h", rvp.data, j * 32 + 24) for _, j in tri]
            s = [sum(k * x[c] for k, x in zip(w, sh)) for c in range(4)]
            s[3] = -s[3]                              # c11 is along x
            d = z - p[ax]
            if abs(d) > limit:
                raise CarbinError(f"{e.name}: {what}: {entry['part']} LOD{lod}: the other side is {d * 1000:.1f} mm "
                                  f"away at {p}")
            cosn = sum(x * y for x, y in zip(n, carcut._norm(vp.frame(i)[0])))
            if abs(d) > 1e-4 or cosn < math.cos(math.radians(0.3)):
                moves.append((vp, i, d, n, s))
        for vp, i, d, n, s in moves:                  # after every reading
            if abs(d) > 1e-4:
                vp.translate([i], tuple(d if k == ax else 0.0 for k in range(3)))
            q = carcut.frame_quaternion(n, vp.frame(i)[1])
            struct.pack_into(">4h", vp.data, i * 32 + 16, *(carcut.s16(c) for c in q))
            struct.pack_into(">4h", vp.data, i * 32 + 24, *(max(-32767, min(32767, int(round(c)))) for c in s))
            vp.turned = True
        if moves:
            counts[f"{e.name}: {what}: {entry['part']}/{entry['material']} LOD{lod}: vertices back on the surface "
                   f"(moved at most {max(abs(m[2]) for m in moves) * 1000:.1f} mm)"] += len(moves)


def op_bumper_strip(c, name, lods, entry, counts, what):
    """One model file (c: parsed, edited in place; lods: the LODs it holds)."""
    import copy
    R = entry["radius"]
    tri_before = carcut.triangle_count(c)              # the geometry check at the end
    e0 = carcut.ModelEdit(c, name)                     # reads only (never committed)
    floors = {}
    if entry.get("lift_floor") == "median":            # the paint's median ambient per LOD (always-drawn parts)
        for lod in lods:
            vals = sorted(_c00(v.vp, i) for p in c.model.parts
                          if not (KIT_RE.match(p.name) and not p.name.lower().startswith(("bumperframe", "hooda")))
                          for v in e0.subs(p.name, PANEL_MATERIALS, [lod]) for i in _verts(v, v.ids()))
            if vals:
                floors[lod] = vals[len(vals) // 2]
    src_parts = tuple(entry.get("parts", ("body",)))   # the always-drawn parts the strip is taken from
    smooth = entry.get("blend") == "smooth"            # the removal copy's lift fades to nothing at the strip's edge

    def slot_r(rem):                                   # (strip radius, whole lift within) of a slot: slot_radius
        return tuple(entry.get("slot_radius", {}).get(rem, (entry["radius"], entry.get("full_to", 0.0))))
    plan = []
    for stock, variants, rem in entry["slots"]:
        R, _full = slot_r(rem)
        if _part(c, stock) is None:
            raise CarbinError(f"{name}: {what}: no {stock}")
        if _part(c, rem) is not None:
            raise CarbinError(f"{name}: {what}: {rem} exists already")
        strips = {}
        for lod in lods:
            bpts = [q for v in e0.subs(stock, None, [lod]) for t in v.ids() for q in v.points(t)]
            if not bpts:
                continue
            g = _grid(bpts, R)
            sel, ref, pts = [], [], []
            mats = entry.get("materials", {})          # per source part: only these materials (default all)
            for v in [v for pn in src_parts for v in e0.subs(pn, mats.get(pn), [lod])]:
                dv = {}
                tids = []
                for t in v.ids():
                    ds = []
                    for i in v.tris[t]:
                        if i not in dv:
                            dv[i] = _nearest(g, R, v.vp.pos[i], 2 * R)
                        ds.append(dv[i])
                    if min(ds) < R:
                        tids.append(t)
                if tids:
                    sel.append(((v.part.name, v.si), tids, dv))
                    pts += [q for t in tids for q in v.points(t)]
                ref += [(v.vp.pos[i], _c00(v.vp, i)) for i, d in dv.items() if R <= d < R + STRIP_REF_BAND]
            strips[lod] = (sel, ref, pts)
        if not strips:
            raise CarbinError(f"{name}: {what}: {stock} has no triangles")
        plan.append((stock, tuple(variants), rem, strips))
    # boxes: the stock part, its kit variants and the new removal part hold the strip
    for stock, variants, rem, strips in plan:
        pts = [q for s in strips.values() for q in s[2]]
        for tgt in (stock,) + variants:
            tp = _part(c, tgt)
            if tp is None:
                raise CarbinError(f"{name}: {what}: no {tgt}")
            if _grow_box_symmetric(tp, pts):
                counts[f"{name}: {what}: {tgt} box grown to hold the strip"] += 1
        # the removal part: the stock part's frame and subsection fields, no geometry of its own
        npart = copy.deepcopy(_part(c, stock))
        npart.name = rem
        for pool in (npart.pool_lod0, npart.pool_lod, npart.aux_lod0, npart.aux_lod):
            pool.data, pool.count = b"", 0
        for s in npart.subs:
            s.ib.data, s.ib.count = b"", 0
        _grow_box_symmetric(npart, pts)
        c.model.parts.append(npart)
    e = carcut.ModelEdit(c, name)
    rem_words = {}                                     # (removal part, LOD0?) -> the damage word of each added vertex
    for stock, variants, rem, strips in plan:
        R, _full = slot_r(rem)
        for lod, (sel, ref, _) in strips.items():
            floor = floors.get(lod)
            refgrid = {}
            for q, cc in ref:
                refgrid.setdefault(tuple(math.floor(q[k] / STRIP_REF_NEAR) for k in range(3)), []).append((q, cc))
            vgrid = _NativeValueGrid(car_native.lib(), ref, STRIP_REF_NEAR) if car_native.lib() is not None else None

            def local_ref(p):
                if vgrid is not None:                   # the same median in C (fm4cars)
                    rv = vgrid.median(p, STRIP_REF_NEAR ** 2)
                else:
                    cx, cy, cz = (math.floor(p[k] / STRIP_REF_NEAR) for k in range(3))
                    vals = sorted(cc for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1)
                                  for q, cc in refgrid.get((cx + dx, cy + dy, cz + dz), ())
                                  if sum((p[k] - q[k]) ** 2 for k in range(3)) < STRIP_REF_NEAR ** 2)
                    rv = vals[len(vals) // 2] if vals else None
                if floor is not None:                   # the removal copy at least at the paint's median level
                    rv = max(rv or 0.0, floor)
                return rv
            src_views = {(pn, v.si): v for pn in src_parts for v in e.subs(pn, None, [lod])}
            kits_lifted = bool(entry.get("kits_lifted"))   # the kit bumpers replace the stock one: no shade
            for tgt, lifted in [(stock, False)] + [(x, kits_lifted) for x in variants] + [(rem, True)]:
                dst_views = e.subs(tgt, None, [lod])
                if not dst_views:
                    raise CarbinError(f"{name}: {what}: {tgt} has no LOD{lod}")
                like = dst_views[0]
                words = rem_words.setdefault((rem, lod == 0), []) if tgt == rem else None
                made = {}
                for (pn, si), tids, dv in sel:
                    src = src_views[(pn, si)]
                    nv = e.new_sub(like, src.material)
                    s0 = src.sub                      # the source subsection's own fields (shadow flag, UV transform)
                    nv.sub.head5, nv.sub.uvx, nv.sub.raw36 = s0.head5, s0.uvx, s0.raw36
                    nv.sub.raw24, nv.sub.raw32, nv.sub.tail4 = s0.raw24, s0.raw32, s0.tail4
                    sp = src.vp
                    for t in tids:
                        tri = []
                        for i in src.tris[t]:
                            key = (i, s0.uvx) if pn == "body" else (pn, i, s0.uvx)
                            if key not in made:
                                n, tg = sp.frame(i)
                                sh = bytes(sp.data[i * 32 + 24:i * 32 + 32])
                                if lifted:
                                    c00, rv = _c00(sp, i), local_ref(sp.pos[i])
                                    if dv[i] < R and rv is not None and c00 > 0.02 and rv > c00:
                                        full = _full                       # the whole lift this close, then a fade
                                        w = (1.0 if dv[i] <= full else
                                             _smoothstep(1.0 - (dv[i] - full) / (R - full)))
                                        tgt_c = c00 + w * (rv - c00)
                                        if floor is not None and not smooth:   # the whole copy at least at the
                                            tgt_c = max(tgt_c, min(floor, rv))  # paint's median (a step at the edge)
                                        if entry.get("lobe"):   # toward FM4's open-surface lobe for the normal:
                                            # the bumper also bends the L1 terms away from the normal (Horizon's
                                            # Beetle: cosine to the lobe 0.90 within 10 cm, 0.99 far away)
                                            lob = struct.unpack(">4h", carcut.sh_lobe(n, rv))
                                            sh = struct.pack(">4h", *(max(-32767, min(32767,
                                                                                      int(round(o + w * (b - o)))))
                                                                     for o, b in zip(struct.unpack(">4h", sh), lob)))
                                        else:
                                            k = tgt_c / c00
                                            sh = struct.pack(">4h", *(max(-32767, min(32767, int(round(x * k))))
                                                                     for x in struct.unpack(">4h", sh)))
                                # each copy deforms as its source does: FM4's damage word is the vertex's model-space
                                # offset at full damage, scaled by a car-wide lattice at the vertex's position (not by
                                # part), so a copy with its source's word dents with it; a source without a damage
                                # stream (the body) never deforms: the word that does not deform
                                still = DAMAGE_STILL + bytes(max(4, like.vp.aux_stride or 4) - 4)
                                word = (bytes(sp.aux[i * sp.aux_stride:(i + 1) * sp.aux_stride])
                                        if sp.aux is not None and sp.aux_stride == len(still) else still)
                                dmg = word if like.vp.aux is not None else None
                                made[key] = like.vp.add(sp.pos[i], n, bytes(sp.data[i * 32 + 8:i * 32 + 16]), t=tg,
                                                        sh=sh, dmg=dmg)
                                if words is not None:
                                    words.append(word)
                            tri.append(made[key])
                        nv.add_tri(*tri)
                    counts[f"{name}: {what}: LOD{lod} strip -> {tgt}{' (shade lifted)' if lifted else ''}: "
                           f"triangles"] += len(tids)
            for (pn, si), tids, dv in sel:
                src_views[(pn, si)].drop(tids)
                counts[f"{name}: {what}: LOD{lod} strip out of {pn}: triangles"] += len(tids)
    # geometry check: each source part lost exactly its strip, every target gained exactly a copy of it, nothing else
    want = Counter(tri_before)
    for stock, variants, rem, strips in plan:
        for lod, (sel, _, _) in strips.items():
            for (pn, si), tids, _ in sel:
                mat = e0.c.model.parts[e0.part_index(pn)].subs[si].material
                want[(pn, mat, lod)] -= len(tids)
                for tgt in (stock,) + tuple(variants) + (rem,):
                    want[(tgt, mat, lod)] += len(tids)
    e.commit(counts)
    got = carcut.triangle_count(c)
    bad = {k: (want.get(k, 0), got.get(k, 0)) for k in set(want) | set(got) if want.get(k, 0) != got.get(k, 0)}
    if bad:
        raise CarbinError(f"{name}: {what}: the geometry check failed (part, material, LOD: wanted, got): "
                          f"{sorted(bad.items())[:6]}")
    for n in [n for s_, v_, r_, _ in plan for n in (s_,) + tuple(v_) + (r_,)]:
        _radius_check(_part(c, n), name, what)       # a lopsided box draws scaled (the first trial's holes)
    # the removal parts' damage stream as the stock part's: one word per vertex, its source's (see above)
    for stock, variants, rem, strips in plan:
        sp, rp = _part(c, stock), _part(c, rem)
        for pa, aa, sa, lod0 in (("pool_lod0", "aux_lod0", sp.aux_lod0, True),
                                 ("pool_lod", "aux_lod", sp.aux_lod, False)):
            n = getattr(rp, pa).count
            if sa.count and n:
                words = rem_words.get((rem, lod0), [])
                if len(words) != n or any(len(w) != sa.stride for w in words):
                    raise CarbinError(f"{name}: {what}: {rem}: {len(words)} damage words for {n} vertices")
                aux = getattr(rp, aa)
                aux.data, aux.count = b"".join(words), n
                still = sum(w == DAMAGE_STILL + bytes(sa.stride - 4) for w in words)
                counts[f"{name}: {what}: {rem} damage words: not deforming"] += still
                if n - still:
                    counts[f"{name}: {what}: {rem} damage words: their source's"] += n - still


# ----------------------------------------------------------------------------------------------
# texture swatches

def _dxt5_block(rgba):
    """one uniform DXT5 block (GPU byte order: standard little-endian BC3)"""
    r, g, b, a = rgba
    c = ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)
    return bytes([a, a, 0, 0, 0, 0, 0, 0]) + struct.pack("<HHI", c, c, 0)


def _pow2(n):
    p = 1
    while p < n:
        p <<= 1
    return p


def write_swatch(data, box, rgba, name="sheet"):
    """The texture with a uniform colour written over a UV box: the base level and every mip level (stored apart, not
    the packed tail) where the box still covers whole 4x4 blocks.  DXT4_5 tiled 2D only.  Returns (bytes, levels)."""
    import xds
    x = xds.Xds(data, name)
    x.check()
    f = x.fetch
    if x.fmt[4] != "dxt5" or not f.tiled or f.dimension != 1:
        raise CarbinError(f"{name}: a swatch needs a tiled 2D DXT4_5 texture ({x.format_name})")
    out = bytearray(data)
    blk = _dxt5_block(rgba)
    w2, h2 = _pow2(f.width), _pow2(f.height)
    packed = max(0, min(w2, h2).bit_length() - 1 - 4) if f.packed_mips else 99   # first level stored in the mip tail
    levels = 0
    mip_off = 0
    for lv in range(0, f.mip_max + 1):
        if lv == 0:
            wt, ht = f.width, f.height
            pitch, off = x.pitch_blocks, x.base_offset
        else:
            if lv >= packed:
                break
            wt, ht = max(1, w2 >> lv), max(1, h2 >> lv)
            pitch = xds.align((wt + 3) // 4, 32)
            off = xds.HEADER_SIZE + f.mip_address + mip_off
        wb, hb = (wt + 3) // 4, (ht + 3) // 4
        rows = xds.align(hb, 32)
        size = xds.align(pitch * 16 * rows, 4096)
        if lv > 0:
            mip_off += size
        x0, x1 = box[0] * wt, box[2] * wt
        y0, y1 = box[1] * ht, box[3] * ht
        if min(x1 - x0, y1 - y0) < 4 or any(abs(v / 4 - round(v / 4)) > 1e-6 for v in (x0, x1, y0, y1)):
            if lv == 0:
                raise CarbinError(f"{name}: the swatch box is not on whole blocks of the base level")
            break
        raw = xds.endian_swap(out[off:off + size], f.endian)
        lin = xds.untile(raw, wb, hb, pitch, 16)
        for by in range(int(round(y0 / 4)), int(round(y1 / 4))):
            for bx in range(int(round(x0 / 4)), int(round(x1 / 4))):
                lin[(by * wb + bx) * 16:(by * wb + bx + 1) * 16] = blk
        xds.tile_into(raw, lin, wb, hb, pitch, 16)
        out[off:off + size] = xds.endian_swap(raw, f.endian)
        levels += 1
    return bytes(out), levels


def apply_textures(media, fixes, car_dir, report=None):
    """The swatches the named fixes of this car's table need, written into its sheets in car_dir (a built car's folder)."""
    if report is None:
        report = Counter()
    for f in fixes:
        for entry in TABLE.get(media, {}).get(f, []):
            sw = entry.get("swatch")
            if not sw:
                continue
            for s in sw["sheets"]:
                p = Path(car_dir) / s
                if not p.is_file():
                    raise CarbinError(f"kit_fixes: {media}: {s} missing for the swatch")
                data, n = write_swatch(p.read_bytes(), sw["box"], sw["rgba"], s)
                p.write_bytes(data)
                report[f"{s}: {f}: swatch {tuple(sw['rgba'])} at {tuple(sw['box'])}, levels written"] += n
    return report


# ----------------------------------------------------------------------------------------------
# a car

def _find(models, suffix, media):
    n = f"{media.lower()}{suffix}"
    return n if n in models else None


def apply(media, fixes, models, report=None, known=None):
    """{file name: FM4 .carbin bytes} of one car -> the same with the named fixes applied.  report: a Counter."""
    if report is None:
        report = Counter()
    table = TABLE.get(media)
    if table is None:
        raise CarbinError(f"kit_fixes: no table for {media}")
    for f in fixes:
        if f not in FIXES:
            raise CarbinError(f"kit_fixes: unknown fix {f!r} (known: {', '.join(FIXES)})")
        if f not in table:
            raise CarbinError(f"kit_fixes: {media} has no {f} entry")
    if "bumper_strip" in fixes and "bumper_shade" in fixes and not all(x.get("after_shade")
                                                                        for x in table["bumper_strip"]):
        raise CarbinError(f"kit_fixes: {media}: bumper_strip replaces bumper_shade; name one (or mark the strip "
                          f"after_shade: the shade lift runs first, so the fitted car keeps today's look)")
    names = {"lod0": _find(models, "_lod0.carbin", media), "lod": _find(models, ".carbin", media),
             "cockpit": _find(models, "_cockpit.carbin", media)}
    if not names["lod0"] or not names["lod"]:
        raise CarbinError(f"kit_fixes: {media}: the exterior model files are missing")
    edits = {k: carcut.ModelEdit(carbin.Carbin.parse(models[n]), n) for k, n in names.items() if n}
    counts = Counter()
    for f in FIXES:                                   # a fixed order, whatever the registry's
        if f not in fixes:
            continue
        for entry in table[f]:
            if f == "bumper_strip":
                for tag, lods in (("lod0", [0]), ("lod", [1, 2, 3, 4, 5])):
                    edits[tag].commit(counts)          # earlier fixes written first: this one adds parts
                    op_bumper_strip(edits[tag].c, names[tag], lods, entry, counts, f)
                continue
            if f == "mirror_part":
                for tag, lods in (("lod0", [0]), ("lod", [1, 2, 3, 4, 5])):
                    edits[tag].commit(counts)
                    op_mirror_part(edits[tag].c, names[tag], lods, entry, counts, f)
                continue
            if f == "bumper_shade":
                op_bumper_shade({"lod0": edits["lod0"], "lod": edits["lod"], "cockpit": edits.get("cockpit")},
                                entry, counts, f)
                continue
            tags = ("lod0", "lod") + (("cockpit",) if entry.get("cockpit") and edits.get("cockpit") else ())
            for tag in tags:
                e = edits[tag]
                if f == "kit_badge":
                    op_badge(e, entry, counts, f)
                    for m, uv in entry.get("point", {}).items():
                        for lod in [x for x in e.lods(entry["part"]) if x in entry.get("lods", range(6))]:
                            sels = kit_tris(e, entry["part"], m, lod, entry["box"], stock=entry["stock"],
                                            kit_only=False)
                            if sels:
                                op_uv(e, sels, uv, counts, f)
                    continue
                if f == "kit_shade":
                    op_kit_shade(e, entry, counts, f)
                    continue
                if f == "panel_dent":
                    op_panel_dent(e, entry, counts, f)
                    continue
                for lod in [x for x in e.lods(entry["part"]) if x in entry.get("lods", range(6))]:
                    sels = kit_tris(e, entry["part"], entry["material"], lod, entry.get("box"),
                                    kit_only=not entry.get("whole"))
                    if entry.get("uvbox"):
                        sels = [(v, t) for v, t in ((v, uv_tris(v, tids, entry["uvbox"])) for v, tids in sels) if t]
                    if not sels:
                        continue
                    if f == "tow_hook" and entry.get("uv"):
                        op_uv(e, sels, entry["uv"], counts, f, material="race_kit_red")
                    elif f == "tow_hook":
                        op_material(e, sels, "race_kit_red", counts, f)
                    elif f in ("lamp_cover", "blank_trim"):
                        op_uv(e, sels, entry["uv"], counts, f, material=entry.get("to"))
                    elif f == "stripe_kit":
                        op_material(e, sels, entry["to"], counts, f)
                    elif f in ("paint_wing", "paint_kit"):
                        op_uv(e, sels, entry["uv"], counts, f, material=entry["to"])
        if not any(k.split(": ")[1] == f for k in counts):
            raise CarbinError(f"kit_fixes: {media}: {f} changed nothing")
    out = OrderedDict(models)
    for tag, e in edits.items():
        e.commit(counts)
        b = e.c.to_bytes()
        probs = carbin.check(carbin.Carbin.parse(b), strict_rev=carbin.FM4, known_materials=known)
        if probs:
            raise CarbinError(f"kit_fixes: {names[tag]} fails FM4's checks: {probs[:3]}")
        out[names[tag]] = b
    report.update(counts)
    return out


# ----------------------------------------------------------------------------------------------
# command line

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("list")
    a = sp.add_parser("apply")
    a.add_argument("media")
    a.add_argument("fixes")
    a.add_argument("indir")
    a.add_argument("outdir")
    args = ap.parse_args()
    if args.cmd == "list":
        for m, t in TABLE.items():
            print(f"{m}: {', '.join(f for f in FIXES if f in t)}")
        return 0
    src, dst = Path(args.indir), Path(args.outdir)
    models = OrderedDict((p.name.lower(), p.read_bytes()) for p in sorted(src.glob("*.carbin")))
    rep = Counter()
    out = apply(args.media, [f for f in args.fixes.split(",") if f], models, rep)
    dst.mkdir(parents=True, exist_ok=True)
    for n, d in out.items():
        (dst / n).write_bytes(d)
    for k, v in sorted(rep.items()):
        print(f"  {k}: {v:,}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
