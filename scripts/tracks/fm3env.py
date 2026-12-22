#!/usr/bin/env python3
"""Whole Forza Motorsport 3 environments FM4 dropped, as new FM4
environments in a content pack. numpy, Pillow (Tools\\py).

    python fm3env.py build <env> [--out data\\mods\\fm3tracks] [--stage DIR] [--reuse-archive]
    python fm3env.py install <env> <content root> [--allow-player-profile]
    python fm3env.py uninstall <env> <content root> [--allow-player-profile]
    python fm3env.py grids <env>          the converted start grids (check)
    python fm3env.py art <env>            export the FM3-branded textures (registry `branding`) as PNGs
    python fm3env.py stage-art <env> <bundle data folder>
                                          (FM4ever Setup's bundle, stage_converter.py) the patches of the
                                          player's repaints (and of any retouched logo) that setup ships in
                                          place of the images, made from data\\art\\fm3tracks\\<env>

What FM4 needs, and where each piece comes from (BORROWED = an FM4 stand-in, listed in the build report):

  render archive   FM3's bin.zip, every file: render objects translated (rmb_convert.translate_v4: FM3's own
                   materials, shaders and draw data, FM4's 7 pass slots), textures BIX0 -> BIX1, the CAFF
                   containers and FM3's compiled effects (.fxobj) as they are; one stored zip mounted at
                   game:\\Media\\Tracks\\<Env>\\bin\\ (as the Launch Track Pack mounts its environments)
                   (plus FM3's sky under render file <model count>; FM3-branded textures replaced by the player's
                   PNGs in data\\art\\fm3tracks\\<env>\\replacements, `art` exports the originals)
  base ribbons     FM3's .pvs (version 24: FM4's reader takes it) with bounds for its bound-less model records and
                   each section's streamed-texture list cut to --stream-budget, .col, .crowd
  every ribbon     cameras converted to FM4's Version 3 (fm3track.convert_cams), pre-race in FM4's rhythm (prerace:
                   FM3's vista, then an FM4 layout's car cuts on this layout's road), CollObjs.xml (FM3's, the same
                   environment), AI (.geo .seg .irt .pit, Level1-3, SegmentProfiles), audio (FM3's bank and
                   ribbon XML)
  environment      TrackSettings: BORROWED FM4 donor's (FM4's tone map and exposure) with FM3's values for what
                   FM3's effects read (FM3_SETTINGS) and the environment's settings_override; staticCarCubemap:
                   FM3's without its x2 exponent (static_cube); lighting probes (.sh, FM3 has none): BORROWED, the
                   donor environment's median probe along every ribbon
  database         Environments, EnvironmentTimeOfDay, ContentOffers / ContentOffersMapping (a new environment
                   is shown only with a mounted offer), Tracks (FM3's rows, FM4's columns),
                   StartGridPositions (FM3's absolute grid projected onto the AI line), SplitPoints (FM3's),
                   TurnSections (from the AI .seg corners); FM4 still has the drift zones, start merges, pit
                   zones, pitting profile and flying starts of these tracks
  strings          the shared strings pack (hzstrings.py; fm3track.ENV_PORTS lists this environment)
  UI art           BORROWED placeholders (listed)
"""
import argparse
import base64
import json
import math
import os
import re
import shutil
import sqlite3
import struct
import sys
import zlib
from collections import Counter, OrderedDict
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "data"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm3track                                   # noqa: E402
import rmb_convert as rc                          # noqa: E402
from fm3track import ci, log, ro, rows            # noqa: E402
from fm4track import read_mlp                     # noqa: E402
from fzip import FZip, write_zip, check_layout, TRACK_ZIP_METHOD    # noqa: E402
from track_models import bix0_to_bix1             # noqa: E402
from xds import Fetch                             # noqa: E402

OUT = ROOT / "data" / "mods" / "fm3tracks"

ENVS = OrderedDict({
    "newyork": {
        "env": "NewYork", "env_id": 12, "offer": 4103, "package": "4d53091054001007",
        "display": "FM3 environment: New York Circuit",
        "fm3": fm3track.FM3_DISC,
        # track id: (ribbon, base ribbon, reverse)
        "tracks": OrderedDict({22: (0, 0, False), 23: (1, 1, False), 24: (2, 0, True), 25: (3, 1, True)}),
        "base_ribbons": [0, 1],
        "thumb": "NewYork",
        # the logo's three sizes, made from FM3's L_TRK_NewYork as made them (unmatte_logo.logo_set): FM4ever
        # Setup makes them on the player's PC (ensure_art); the small one 132x68 as FM4's Le Mans
        "logo": {"unmatte": "plain", "small": (132, 68), "kinect": "frame"},
        "etod_id": 27,                   # EnvironmentTimeOfDay: the free id in FM4's 0..36 (FM4 dropped it)
        "etod_donor_env": 8,              # Le Mans' row: temperature, description, icon
        "donor_track": 100,               # FM4 columns FM3 lacks (Kinect lap count, satellite image, ...)
        "settings_donor": "LeMans",       # TrackSettings and lighting probes of this FM4 environment
        # FM3's shaders light a lightmapped surface with DarkColor + (LightColor - DarkColor) * lightmap
        # (xsd of road_blnd_2); FM3's own tone map lifted the street canyons' shade (ToneMappingLevels
        # DarkCurveBoost 12), FM4's filmic curve does not: DarkColor lifts it instead Signs and light
        # strips blew out to white bands with wide bloom. FM4's bloom starts at an absolute level
        # (bloomCutoff) and FM3's LightColor 1.8 lifts every sunlit white surface above FM3's own 1.4:
        # LightColor 1.4 with DarkColor in proportion (the auto exposure restores the level), bloomCutoff
        # 2.4 (A/B); the glow materials' self-illumination (1 + alpha * c360_0.x, up to 4x) at a fifth
        # (scale_glow; A/B on the pre-race cuts: the Hyundai building's strips thin lines, neon readable):
        # FM3's textures read as FM3 reads them and FM3's fog switched on, as Positano (21.5); the lighting
        # re-tuned against FM3's own New York pictures (UI4\Track_Images\NewYork1-3, no FM4 twin): non-sky
        # luma p5/25/50/75/95 9 / 42 / 67 / 125 / 229 against FM3's 11-16 / 31-48 / 45-102 / 101-166 /
        # 180-243 (was 4 / 16 / 26 / 78 / 211); the shaded road bluish as in FM3's (hue 214 / 196-203)
        "fm3_texture_space": True,
        "fog_clamp_near": True,
        # FM3's own New York fog for FM3's effects (40 % at 770 m, warm; FM3 lerps it in gamma space, so its values
        # stand as they are): clamp 0.4 (Near; FM3's FarDensity, taken as FM3's own clamp [I]), slope 0.4 / 770 =
        # 5.2e-4 per m (FM3's Near 0, Far 770) with Le Mans'
        # FarDensity 0.03 (FM4's own density for the cars and crowd, unchanged): Far 0.4 + 0.03 / 5.2e-4 = 58.2
        "fog_override": {"Color": {"r": "0.800000", "g": "0.780000", "b": "0.700000"},
                         "Near": {"value": "0.400000"}, "Far": {"value": "58.200000"}},
        # Lighting for gamma-space shading: DarkColor 0.01 / 0.01 / 0.02, LightColor 0.96, the deeper-shade step "1/2"
        # from the steps sheet: ground luma p5/25/50/75/95 13 / 36 / 51 / 78 / 216
        # against 20 / 50 / 67 / 103 / 209 at DarkColor 0.12 / LightColor 1.0 (FM3's pictures' p25 / p50 31-34 /
        # 45-49); LightColor trimmed from 1.0 so the auto exposure keeps the sunlit road at p90 214. skyScale stays
        # Le Mans' 0.7 (sky luma 115, FM3's pictures 106-131) [New York's shade]
        "settings_override": {"DarkColor": {"r": "0.010000", "g": "0.010000", "b": "0.020000"},
                              "LightColor": {"r": "0.960000", "g": "0.960000", "b": "0.960000"},
                              "bloomCutoff": {"value": "3.200000"}},
        "glow_scale": 0.1,
        # distant buildings turned from pale to dark and the trees before the loop appeared late (issues 11, 12): the
        # objects over 8 m and their streamed textures joined over the 3 sections (about 150 m) before and after, up to
        # 100 MB of streamed textures a section (FM3's own: up to 91.5)
        "lookahead": (3, 8.0, 100.0),
        # the far buildings at the end of the start street (127 W 36th, 1359 and 1385
        # Broadway): every section that lists them also streams their textures. FM3
        # streams them only from section 4 / 12 (the look-ahead from 3 / 9: sections
        # 0-2 are at its 100 MB cap), so from the start straight they drew their pale
        # resident copies and turned dark at the boundary. At most +1.7 MB a section
        "stream_listed": {301: "BLDG_NY_127Park_W36_001", 300: "BLDG_NY_1359_Broadway_001",
                          302: "BLDG_NY_1385_Broadway_001"},
        # the cube-map reflection of FM3's *_refl* materials (c0.x) under FM4's realtime cube map: the JVC globe flashed
        # white as it turned and the building glass glinted
        "refl_scale": 0.5,
        "ps_scale": {859: {0: (0, 0.5)}},          # OBJ_NY_loop_globe_001 (the JVC globe): reflection x0.25 in all
        # Sign panels FM3 mapped with mirrored text on one side (issue 3: the blue banners past the
        # start read backwards): model: [(part, material, normal axis, sign)] whose u is flipped
        "flip_u": {183: [(1, 6)]},                # BLDG_NY_Morgan_Stanley_001: the Morgan Stanley banners
        # pre-race: FM3's #1 (Times Square from 25 m up, 10 s; the four ribbons share one file), then FM4 Le Mans
        # ribbon 1's car cuts with the car 30 m past the start line, under the start gantry
        "prerace": {"vistas": [1], "donor": ("LeMans", 1), "at": 30.0},
        # Streamed textures carrying FM3's branding (found by inspection over all 2,110 .bix and 633
        # CAFF singles; the singles have none): exported by `art`, replaced by
        # data\art\fm3tracks\newyork\ replacements\_0x<id>.png when present. id: where it shows.
        "branding": OrderedDict({
            0x98: "start / pit skybridges and the street-light banners: an atlas, FM3's logo at the top left",
            0x3f5: "the scrolling 'Welcome to Forza 3 - Where Dreams Are Driven' on the skybridge signs, Hershey's, "
                   "1 Times Square, the Marriott (anim_diff_scrollu_glow: u scrolls one texture width per 4 s, "
                   "5 s on 1 Times Square; alpha = glow)",
            0x460: "vertical XBOX 360 / Microsoft / Hyundai signs, FM3 logo at the bottom (1600 Broadway, McDonald's)",
            0x502: "1 Times Square: FM3 logo over a video panel",
            0x50b: "1 Times Square and two billboards: the big FM3 logo",
            0x584: "the skybridges' faces (start / pit): FM3 logo",
            0x6b4: "barrier billboards, balcony banners, 6 Times Square, 1501 Broadway (scrolls vertically there): "
                   "FM3 logo on black",
            0x7c0: "1 Astor Plaza: the 'Home Stretch' poster, FM3 logo at the bottom",
            # found by a red-mask template match of the FM mark: 512x256,
            # its right half (x 261-511, y 140-250) five white poster panels
            0x387: "Pirelli / THEATRE building front + five FM logo / XBOX 360 white poster panels (the tall "
                   "pink-pole sign by the start)",
            # CAFF single textures (_0x<id>.bin, resident, no streamed copy), 256x16: the two bands of the wrap-around
            # ticker on Times Square Studios (BLDG_NY_TimesSquareStudios_002, anim_diff_scrollu_glow: u scrolls one
            # texture width per 4 s, 2.4 widths visible round the wrap, so it must tile left to right; alpha = glow
            # mask) and inside 4 Times Square (1 s per width)
            0x68c: "Times Square Studios wrap-around sign, upper band: white 'FORZA MOTORSPORT 3' (scrolls)",
            0x68d: "Times Square Studios wrap-around sign, lower band: orange LED '...TURN 10 FORZA MOTORSPORT 3...' "
                   "(scrolls)",
        }),
        # World Tour pin: FM4's map is roughly linear in longitude / latitude over its US pins (Indianapolis
        # 182, 22; Road Atlanta 273, -303; Road America 55, 258; Sebring 380, -701): New York 74.0 W 40.7 N
        # (790.0, 75.0) would place it. Not shown: the ported tracks are Free Play only and stay out of World
        # Tour
        "map": None,
    },
    # Rally di Positano: FM3's whole Amalfi environment (the Road Racing Track Pack; FM3 environment 0), its 10
    # layouts, as an environment of its own: FM3 had it apart from the Amalfi Coast circuit
    # (environment 32), and the two names swap back (FM4's
    # circuit "Amalfi Coast" again (strings, fm3track.ENV_PORTS / RENAMES).
    "positano": {
        "env": "Amalfi", "env_id": 63, "offer": 4102, "package": "4d53091054001006",
        "display": "FM3 environment: Rally di Positano",
        "fm3": fm3track.DATA / "fm3" / "packs" / "RoadRacingTrackPack" / "Media",
        "env_row_from": 0,                # FM3's Environments row 0 (id 0 often means "none": 63, decision 9.2)
        # track id: (ribbon, base ribbon, reverse): Full Circuit, Stages A-D, and their reverses; all on base 0
        "tracks": OrderedDict({120: (0, 0, False), 122: (2, 0, False), 123: (3, 0, False), 124: (4, 0, False),
                               125: (5, 0, False), 126: (6, 0, True), 128: (8, 0, True), 129: (9, 0, True),
                               130: (10, 0, True), 131: (11, 0, True)}),
        "base_ribbons": [0],
        # the game names the art RIB_<thumb><ribbon + 1>, L_TRK_<thumb>, Track_Images\<thumb>1: a thumb of its own
        # (FM4's L_TRK_Positano / RIB_Amalfi2, 8 are the circuit's); the placeholders from FM3's Positano / Amalfi art
        "thumb": "RallyPositano", "fm3_thumb": "Positano", "fm3_rib_thumb": "Amalfi",
        # FM4's L_TRK_Positano reads "RALLY di POSITANO": the rally's logo
        "fm4_logo": "L_TRK_Positano",
        # ... and FM4's circuit (environment 32, tracks 121 / 127) gets FM4's own L_TRK_Amalfi, FM3's "AMALFI COAST"
        # logo redrawn for FM4's Track_Logos / _SM frames but unused (Environments.ImagePath and Tracks.Logo /
        # LogoSmall name L_TRK_Positano). Its Kinect size, the one the game computes from ThumbImageName 'Amalfi',
        # is the rally's art: replaced by the large one scaled, or the player's PNG
        "fm4_relogo": {"env": 32, "tracks": [121, 127], "logo": "L_TRK_Amalfi"},
        "etod_id": 38,
        "etod_donor_env": 32,             # the Amalfi Coast's row: the same place
        "donor_track": 121,
        "settings_donor": "AmalfiGP",
        # FM3's textures read as FM3 reads them (FM3's effects shade in gamma space and write no sqrt; FM4's gamma
        # flag squared the streamed art twice: doubled contrast) and FM3's fog switched on (its clamp from the fog's
        # Near); lighting re-tuned to FM4 Amalfi Coast's brightness with them: ground luma p5/25/50/75/95 26 / 53 /
        # 81 / 117 / 207 against FM4's 17 / 36 / 74 / 103 / 214 (was 8 / 20 / 39 / 78 / 221)
        "fm3_texture_space": True,
        "fog_clamp_near": True,
        # FM4 AmalfiGP's fog for FM3's effects: clamp 0.7 (Near), slope 0.017 / (122 - 0.7) = 1.4e-4 per m, the
        # colour the square root of FM4's 0.2 / 0.4 / 0.6 (FM4's own density, FarDensity, unchanged)
        "fog_override": {"Color": {"r": "0.447000", "g": "0.632000", "b": "0.775000"},
                         "Near": {"value": "0.700000"}, "Far": {"value": "122.000000"}},
        # Lighting for gamma-space shading: LightColor 0.92 (about the square root of FM4's 0.8), DarkColor 0.08
        # (FM4's dark / light ratio, square-rooted); FM4 Amalfi Coast's SkyboxIndex 0 drew no sky (FM3's dome is the
        # .pvs's extra model, drawn with index 1 as on New York / Le Mans: grid run pA)
        "settings_override": {"DarkColor": {"r": "0.080000", "g": "0.080000", "b": "0.087000"},
                              "LightColor": {"r": "0.920000", "g": "0.920000", "b": "0.920000"},
                              "bloomCutoff": {"value": "3.200000"},
                              "SkyboxIndex": {"value": "1"},
                              "skyScale": {"value": "0.660000"}},
        # the town by the hotel (3.0-4.0 km, sections 60-80): FM3 lists these buildings there but streams some of
        # their textures only from other parts of the lap, so from this road they drew their 32-pixel resident copies
        # (the building above the hotel soft in the track picture). Every
        # BLDG_ object a section 60-80 lists within 150 m of its road with such a gap, all levels of each, plus
        # PTD01_037 and the overpass seen in the track picture: streamed in sections 60-80 only (552 slots, at most
        # +16.1 MB a section; the lap's largest list 116.8 -> 117.1 MB)
        "stream_listed": {1097: "BLDG_Amfi_PTB02_LOD00_006", 1098: "BLDG_Amfi_PTB02_LOD00_001",
                          1145: "BLDG_Amfi_PTD02_Wall_033", 1148: "BLDG_Amfi_PTD02_LOD01_002",
                          1215: "BLDG_Amfi_PTD02_LOD00_002", 1277: "BLDG_Amfi_PTB02_Bridge_LOD01_002",
                          1278: "BLDG_Amfi_PTB02_Bridge_LOD02_001", 1299: "BLDG_Amfi_PTB02_Bridge_LOD01_003",
                          1301: "BLDG_Amfi_PTD01_037", 1302: "BLDG_Amfi_PTD01_LOD02_010",
                          1320: "BLDG_Amfi_PTB02_Bridge_LOD01_001", 1323: "BLDG_Amfi_PTB02_044",
                          1324: "BLDG_Amfi_PTB02_LOD00_003", 1325: "BLDG_Amfi_PTB02_Bridge_LOD00_003",
                          1337: "BLDG_Amfi_PTB02_004", 1338: "BLDG_Amfi_PTC02_Bridge_E_LOD02_001",
                          1345: "BLDG_Amfi_PTB02_House_D_001", 1348: "BLDG_Amfi_PTB02_Bridge_LOD00_002",
                          1350: "BLDG_Amfi_PTB02_LOD00_011", 1354: "BLDG_Amfi_PTB02_Bridge_LOD00_001",
                          1356: "BLDG_Amfi_PTB02_034", 1357: "BLDG_Amfi_PTB02_LOD00_010",
                          1358: "BLDG_Amfi_PTD01_LOD01_010", 1386: "BLDG_Amfi_PTD01_Overpass_001",
                          1387: "BLDG_Amfi_PTD01_043", 1410: "BLDG_Amfi_PTB02_LOD01_011",
                          1428: "BLDG_Amfi_PTD01_House_D_001", 1460: "BLDG_Amfi_PTD01_LOD00_010",
                          1473: "BLDG_Amfi_PTD01_042", 1512: "BLDG_Amfi_PTD01_005",
                          1554: "BLDG_Amfi_PTC02_Bridge_C_LOD02_001", 1589: "BLDG_Amfi_PTB02_LOD02_001",
                          1607: "BLDG_Amfi_PTB02_LOD02_003", 1746: "BLDG_Amfi_PTC02_Bridge_C_LOD01_001",
                          1758: "BLDG_Amfi_PTC02_Bridge_C_LOD00_001", 1766: "BLDG_Amfi_PTC02_Bridge_E_LOD01_001",
                          1847: "BLDG_Amfi_PTB02_LOD01_001", 2074: "BLDG_Amfi_PTB02_LOD02_011",
                          2175: "BLDG_Amfi_PTD02_LOD02_002", 2176: "BLDG_Amfi_PTB02_LOD01_003",
                          2177: "BLDG_Amfi_PTB02_LOD01_010", 2183: "BLDG_Amfi_PTB02_LOD02_010"},
        "stream_listed_sections": (60, 80),
        # the palms (FM3's only VEG_Palm_ render objects, three levels each): every level listed wherever one is, so the
        # level the game picks by the car's distance is there (GitHub issue 152: the island's palms blinked in and out
        # at 7.9-8.15 km, 3 to 6 of 9 drawn at 650-860 m)
        "level_lists": {32: "VEG_Palm_A_LOD00_001", 702: "VEG_Palm_A_LOD01_001", 701: "VEG_Palm_A_LOD02_001",
                        33: "VEG_Palm_G_LOD00_003", 932: "VEG_Palm_G_LOD01_003", 844: "VEG_Palm_G_LOD02_003",
                        34: "VEG_Palm_H_LOD00_003", 879: "VEG_Palm_H_LOD01_003", 891: "VEG_Palm_H_LOD02_003"},
        # ... and the 9 palms on the island off the road at 4.15-4.35 km (118-274 m from the AI line; record x, z) drawn
        # as their far card up to 2.4 km (FM3's 900 m: they popped in at 3.25 km, 890 m ahead; FM3 lists the cards out to
        # 2.17 km), every level listed in the sections that list any of them, gaps of up to 16 sections bridged: listed
        # from 0.85 to 9.4 km, the island behind the car at the start and in the cliffs at the end
        "far_reach": {"positions": [(-1212.5, -1044.3), (-1221.0, -1039.9), (-1223.0, -1025.5), (-1283.2, -1051.0),
                                    (-1279.2, -1038.5), (-1274.6, -1019.8), (-1261.0, -1006.0), (-1264.7, -1010.0),
                                    (-1384.3, -972.0)],
                      "reach": 2400.0, "bridge": 16},
        # ... and every palm listed wherever it can be seen: FM3 starts naming some in open view (three on
        # the headland at 1.8 km, 450 m ahead, from section 36 on; 34 such pops on a lap each way). The
        # table: for each level of the 200 palms, the 50 m sections with a clear line from the road to the
        # palm at the level's distances, made once with. "hold": palms without a far model keep their last
        # one out to 2.4 km, and those without a middle one keep the near one until the far one takes over
        "sight_lists": {"hold": 2400.0, "table": (
            "c-oDce~cbQ8OLXD>FwN)_uUmtsq}c?H5y2WhEs#7a^8y}{IID+6h#n13n>JNa6|}1n!ejyL4pDS{t&D{lu9rVB>ap8&0A1f><<cpV4<+"
            "K5a_kNcdrM1_ukvvah}=T+1cIMcig1(?&Z_x`#jG)GxN;sd&SGIzlRZj+&U^ei?+<~;YbUS2D&l&c_M?@$uB<qCq_Ii`E+Q@oXQFy3M-"
            "qpgsHo}U?qLpTNb^aB03<Bk+t%btv?kIjaf0WR=%-yOl4(k>k3zqy7gQ4q(Qrckh)K;)In54Y!rRsQW^SF9y#<1-p#FqBz`CoWDqO<*&"
            "*O)Yo7$6LIE*BDEchWDDnYC#@MenY@6T_wWx%Syd+17m0P!cZ5C%@3@F$TKL8~01=U#O8i^I+=l*RM3aJx>mShla#Rq>2z5rr#cTE|xX"
            "!{3;vFM9KVt2jd(|>LM@+aAd=m2CRTD0Sey<%PrHb$l><nB29@3g$dF+w83BWg8LU$O|F0WBjQ?hJx=Uh`I3n9^bZgbRfYmf^@s2C<Rb"
            "Km>|GPlqu@zP|IMx3M_Lgvbys1U?`sVzY!KLaj~?xo_vMRYHI$gaAo}G?~!fc0R2V0wkSBQXxQ?P!k543C-q^k6yh^C@C)<rc6l%uTH9"
            "vZ|<6TOW`gc3U>jq+1kVNl1I+kb#NaS@(6_r<qb$W8|zL9l3l$KItmb%Bj@Z|C5b3gyMQPn0wf#J_B^s`*LC@bS~+(C5rmu)Bwb&m5k0"
            "i)6jelkWFm435do5o=-oWB>5b+4g=t^sDfW?w@BzR`_PB3cq_P5t!phTct~ijj5<fQz$OZooVxykVi*H_#ZZ`g8JxH=UkwL5sqDB8ZMc"
            "#Vz2Z9w{W(APciYBvi`tGS|!3zJ}Y4RVR+I@8ni8mR-k=5_qbugP3FCR1@+!yRn#L6Qtzw_`R!3r%DFKSN043hpkSf?yU%Uap_&Lf9%z"
            "T~X{B3J=m@>WLQ{q&%8q|<o>NY+Z>xns}W(-|vOZ<6^EWRTPfohH>MCiSe9qu(F;R93PMAtGY+uDbi*pP0?`42czkTdBHBMR!fqpSY`u"
            "NGjwLtrjEc^96UY$_gL~D=qi=nY269lEwj+`NYh5d%Y<vbfJ1k9HRz5x&~UqT3SGayimk+G>Sl1B_PQv#R?qiWCXc-)WrjG>)z!DN`=;"
            "PBr8-;g;GQ&q@_X|_ny8#BSc8cAi5U|!2?J}h}2seMVgUNg4k^9P1<~P8VYsKNLQ*?_MSME6A~jzkem>UNDu-f6A{Uz4xYn%A1g-GKv6"
            "_&SQ%1?h$2iVG!i6=NKYdgM_%+B%ki=MHX8DE9dzpnqL?IrC|2*$eM^g}Yp{-%Mx-Z*B}`M6I*LRQnF(Uoc|-wA-8lW5ZS4%%wC{G0x9"
            "3gXI@1XoCJRJs-@Pj2k`EUTmE<Li^8!doUdXxzw^EW9GyeO)hl461KomlND1@H-_)AA{x&dS#pO%)!5DSemBu~(-38oq#Hq>E5Dh6(D`"
            "S{!ALWl_gk_btxfDj-Gp<N$Ob}(8=>q%TBZ;Unyj|l-HOf{50SHhaU|LJ6#2n+6d2sVE}topLdDk>s+WF;z0VoKZ{p?^C2Z}D+qJDiBt"
            "g+K#$$EMmoHsVc+BW$Kp#0aTvK&+^1X$s>PiMmEeyR;QkM<iCf$V$kp08+H#iB?um-Ba%F7|Zyj2X33eb(9>WX&PE4><<W*m_UQM4Tx2"
            "D;TYXullX)LVMP|wQ3AxS!x%xsL3g!rK!#&Mx^_Bb?SVUEq5ld(A%SXQc_9q3nnB!kP@&7AwFqIeaOm^~AwcY?Cy#{I0#aQW2^k>tn*-"
            "Mz=EXpAH5q72Xf*(0nXIHj%|qaBoSjifO6@2@9-lsA9z!u0j-+5v%_Eb~OrJ@SWquh#?Y};K+yFLdpyOiMB@Gk1RRF}IOBm!<7-`;9(J"
            "=yq9Z(zMFb2GBpiWP;Zw+zW2upkkX^Gt2zE+0Rglnijv?mEpr+9HYG10S3$S)IuOSA3mUl57VNU|r;ytLbwgOCUJL?uFgdqU;Q=e)DP7"
            "oDBcH0kaKh&968MUEz2hL(COR8{~{SXu4ehOyaW^K2176q_(0icR>KnadV1EM(MTQ?~FD^1GQ40~QZYZlOW{<;K|y`(YS6@?s!#Y5`)y"
            "Y26g>NX7mcJvO@#;^d6XTlcWe)|Un=Z$K=lE`zHlU2XDgpFNe7SV6HBKr&Xw86ut*?)+p*;!7Y}0YqU1b(#h*Z@rior~r!CNj;}XpI~I"
            "DGYM8;ETmRwNdaQVn_!8R$<C$y5K*Vx7eK6dj3fx{znB$vORS@~$I1>P-D_{}tW*gBq7VW^A+)LUEXK6lJS`A}{JJ0nNHPPQv>3!A(my"
            "&6VVd1$)Pojo>%j^j)ZNpvM|&;=D<&Wcq1QT(8aTSbDa#8WMJuRZu<|2+s)C^oeWI1j>GS<|1w-c&h)5`&tFQNuu3~oe8<tsF<3BzWTR"
            "}Y#Yq}@0!|xoG%p+la5rYOqvPy|T@AfaI?lyY`edb)3XSYNM5Q$J#`1$O)j>-xk3M=24TfV5ccx0>q!mY?h`lh*~EzAx%Ys#{F^V|z&g"
            "al=I`R&}5Dum2!q4S7DGoZLMv#pmR{HjyFdiQs)94H38M%YR8#oa!JXxZ#qf)F59<ZDYZ04{Ci0I}msRtW+N%Hr-Q_oY!3q6?`32nf;D"
            "yCoT;NNAJ^5hPuu;Ip;e_bRL~y++v>t?OD*?RurP`^)Y&3w!lm`}70dr7Gn2-4{(J)RInn*q#2^y>}3&m(a!C-eiast-CHMN8-FVM3*2"
            "sdbs<bN(c~z5FlI#Nrg6bH<;M#)hVI=`6pD!;QW(jl-*hxa{T-Q13e<56|Do3MAXb5p`y39_Wb?5tUzG`V!=w6&C3W!A}e<M&LKs3b-<"
            "u}QE*o}kBI)@{KXPqxE1i_$@x!c)ip~lW!dxmd|QHKHk;1}mSkn%LUh_2tAk@D2oewiNHT%bCM#8?2R%USv^ENdAG%Lp6=>AmhWsKTe%"
            "liK9hO6~j)<28EzuW1xDb*GJr$fst+3fBJO9J^2oQ@OKMErq(vb!v7IMs@5UgC!iK#=f?2_Xas;cY)(kr{PO#s9$yx>TKriX~*7d)8u&"
            "=3egPl$WKR~Pz+5=6Q(M2KB@8L(EIQD-dthg&hE$0H4pI3i!N2f(!`Aa<I`!U9iYTd~j{N`|p1U!{Jsa1-t^r{QBjtY`=DNb%MQHYq^t"
            "C`_ktY=H@Dpx43;7)Rgla3$`-H#Yz&4r7?E3>vzHT!nFboOX*==(N`XNvtqrBxgmZ_3$tcS~37+k`O>Fjcq(ZNnQZ4`M4)uglX^HTsGL"
            "Zp1Ug%3f2)F5DS$G1)C!zBb1FO*xW>wzDHFN0iuWq5Jg0jedll?U3P&>4`LLFg+iIo<_IZ9#N8sBo6GL%`(aNZjSxV336Tg<L^RX)*#S"
            "IWddziOCIZCnQJA!;tm~iYWyPab08v=Evj3l$ThU}arVfaemU3|hn9NEKA-Gz5tbe;o2oQx3APS*w{~no;@T~$J5H4g$gzC%+7ivmZhB"
            "d|uy@X&?0O=t#ON9W*2#pnl`tb>a7&bUl>|ZiBtAJQ(pIwI7y^&M!&$&>^Gc$17Fs93Ei}Xa8FOK{@R*V!6g*<5J5l$UEn`c+HzPv<qK"
            "&;G7Q(*uA;j@txgkY0eHF(DWuF<+^B6-)=(g3k)x$hpN&lvI<VlPf~3&TjOPP=ySTdIfvu_P^_5D_4Xh}I8Yqliccq<2IN$wY+m5$Q8S"
            "v^}r6#BI9rig6fX)xcr5DSfTuGQ_SWuQdxoArsojgyhX(EVMBaa!9$*##qQF($o?C<l%FNF}zBFsn+C|l!7nDis9vS-Sx`0i6)&~fLPI"
            "GqRd~?ju1Qf8Um4Q69io_d~gWY9q4vEQd}9pmpg}HCvkJ#Y$l?&hmThw)5Axw0=cL1eG#cikb5g<i%4C9+*f&mE*|lBvgFT(%J*=R-4Z"
            "L0R0b*vD}Sn7J)}S$uLS)V%DC<{<!|qGK<wljFC=+CM8p~J=gN}Em-55%bCru!zWk+fy#(PwL$(i9{;C>)!<CoB)X9(&svi#G_-e%?($"
            "nWj)sHw*64uGpyA#Bh)C)BE->p8AAYKV_Q*}2>U0uEhuro|`jj9;dS8u>f$aG`~jM0wjVGwFH<U%g}^Lq6NLvp@|bN7wvWd<Hgz9GzuK"
            "@)r#HD@DV8d6{2sL(Jy9OtDB`I&jn03Kt-;7O1MP2F|oxdS-5q7;s~<Ko-7W2|4n0I)^3WEhuNcSK{9>?Bc>FP_!Tw@!q@gw5V78Kd*9"
            "AH$q3nMCZl*t$f8tc--B&1gb;VY<p11}mshZl!HKG=N9gs6a%du#=eRf17+Pt^"
        )},
        "slot_kinds": {20: 4},            # FM3's road detail map as a plain texture
        "linear_textures": [0x32a],
        # the sea (ocean_anim_norm_refl_5) reflected FM3's pale environment cube at c2.x = 0.5 and drew white under FM4's
        # tone curve: a fifth of it, turquoise as on FM3 (offline A/B on a frame capture)
        "ps_shader_scale": {"ocean_anim_norm_refl_5": {(2, 0): 0.2}},       # ... read without gamma, as FM4 reads its own kind-20 detail map
        "lookahead": (3, 8.0, 100.0),
        # pre-race: per ribbon FM3's first wide vista (picked by prerace_pick), then FM4 Amalfi Coast ribbon 1's car
        # cuts with the car 30 m past the layout's start line
        "prerace": {"vistas": "auto", "donor": ("AmalfiGP", 1), "at": 30.0, "at_start_line": True},
        # Stage A (ribbon 2, track 122) only: FM3's opener (cut, keys 0 / 16.0 s) pans yaw 116 -> -18 deg
        # from the sea to the town with a zoom from FOV 24 to 46, 14 s on screen (117 deg at 8.4 deg/s);
        # FM4's openers hold one view about 10 s (pan median 6 deg, p90 13 deg and 1.4 deg/s, at most 2.9
        # deg/s; zoom at most 4.6 deg). the pick (option B2): the town end of that pan, 12.43-14.0 s of
        # its keys (yaw +12 -> -1, FOV 41.5 -> 43.6, the eye still), played over 10 s: 13 deg at 1.3
        # deg/s, as Suzuka's. Stage A reverse (ribbon 8) keeps the same file's pan (change route A only).
        "prerace_window": {2: {0: (12.43, 14.0, 10.0)}},
        # FM3's title update 4: new cameras for ribbons 4 and 10 (Stage C and its reverse)
        "tu_cams": fm3track.DATA / "fm3" / "update" / "tu4" / "disc001" / "media.zip",
        # replay cameras: FM4 Amalfi Coast's own on the stretches the rally shares with the circuit
        "segcams_donor": {"forward": ("AmalfiGP", 1), "reverse": ("AmalfiGP", 7)},
        "map": None,
    },
    # Sidewinder Proving Grounds: FM3's DLC environment 22 `TestTrackinfield` (the Motorsport Legends pack), its 18
    # layouts (9 base ribbons, each with a reverse), under FM3's own ids: FM4 has no environment 22,
    # no tracks 49-66 and no TestTrackinfield folder, on its discs or in any of its packs. The rows are in the pack's
    # db patch, not on FM3's disc (fm3_db); the names in the pack's string tables (fm3track.ENV_PORTS). The pack: the
    # Motorsport Legends pack, or the FM3 Ultimate Collection's Forza Ultimate Track Pack (the same track files; its
    # own db patch and string tables give the same rows and names), whichever is here
    # (fm3track.SIDEWINDER_PACK).
    "sidewinder": {
        "env": "TestTrackinfield", "env_id": 22, "offer": 4105, "package": "4d53091054001009",
        "display": "FM3 environment: Sidewinder Proving Grounds",
        "fm3": fm3track.SIDEWINDER_PACK[0],
        "fm3_db": fm3track.SIDEWINDER_PACK[1],
        # track id: (ribbon, base ribbon, reverse): layouts I, A, C, B, D, G, F, E, H on ribbons 0-8, the reverses
        # on 9-17 (FM3's rows: RibbonIndex / ReverseIndex)
        "tracks": OrderedDict([(49 + r, (r, r, False)) for r in range(9)] + [(58 + r, (9 + r, r, True)) for r in range(9)]),
        "base_ribbons": list(range(9)),
        # the art under a name of its own (FM3's is its development name, TestTrackInfield); the placeholders from
        # FM3's L_TRK_TestTrackInfield / RIB_TestTrackInfield<n> / TestTrackInfield1 (FM3 disc 1's UI zip)
        "thumb": "Sidewinder", "fm3_thumb": "TestTrackInfield",
        "ui_templates": {"UI4/Logos/Track_Logos_SM": "L_TRK_Mugello"},       # 132x80, as most of FM4's
        # the logo's three sizes from FM3's L_TRK_TestTrackInfield as made them (white letters:
        # unmatte_flood; the Kinect size the ink at 2x; transparent pixels black)
        "logo": {"unmatte": "flood", "small": (132, 80), "kinect": "ink", "clear_transparent": True},
        "etod_id": 39,                   # EnvironmentTimeOfDay: after New York 27, Bugatti 37 (unused), Positano 38
        "etod_donor_env": 11,             # Mugello's row: Tuscany, as FM3's location for Sidewinder
        "donor_track": 35,                # Mugello Full Circuit (Kinect lap count, rich presence)
        "settings_donor": "Mugello",
        # Positano's values (21.2): FM3's DarkColor 0.15 / LightColor 1.5 under FM4's filmic curve
        # crush the shade and blow out the concrete; FM3's sky dome at Mugello's skyScale 1.1 is white.
        # The ground's hue (with an FM3 gameplay frame): the shading is FM3's own and right (FM3's
        # terrain formula on the bound textures: grass hue 37 deg, FM3's frame 38-39); FM4's filmic
        # curve, a very short linear section (linearStrength 0.04) and a strong toe, stretched red
        # against green in the mid-dark ground: 24-28 deg on screen. A flatter curve with the exposure
        # 2 stops down (the tone shader adds filmicTone's exposure in stops; the auto exposure does not
        # undo it: -1.00 stops against +1.00) gives 31-34 deg, chroma 41-59 (FM3's 40-60), hills and
        # road neutral, with FM4's DesaturateAmount 0.85 (the 0.6 of the first build is gone). Offline
        # model of the tone map checked against the game's frame to 1 deg: FM3's textures read as FM3
        # reads them and FM3's fog switched on, as Positano (21.5). With the texture contrast no longer
        # doubled, the mid-dark ground is off the curve's toe and Mugello's own curve gives FM3's hue:
        # that filmicTone workaround is off (linearStrength 0.04, toe 0.16, exposure +0.30, Mugello's;
        # was 0.30 / 0.08 / -1.70). Layout I at 1.2 km, against FM3's frame: grass beside the road hue
        # 40.1 / chroma 59 (FM3 40 / 68), beyond 39.4 / 81 (39 / 51); the workaround kept with the fix
        # gave 41.1 / 40 and a flat ground (p5-p95 80-184). Ground luma p5/25/50/75/95 48 / 127 / 149 /
        # 171 / 211 against Mugello's 68 / 111 / 135 / 165 / 233 (was 48 / 84 / 98 / 114 / 169)
        "fm3_texture_space": True,
        "fog_clamp_near": True,
        # FM4 Mugello's fog for FM3's effects, as Positano's: clamp 0.7 (Near), Far 122 (slope 0.004 / 121.3 = 3.3e-5
        # per m with Mugello's FarDensity 0.004, FM4's own density, unchanged), the colour the square root of
        # Mugello's 0.66 / 0.85 / 0.86
        "fog_override": {"Color": {"r": "0.812000", "g": "0.922000", "b": "0.927000"},
                         "Near": {"value": "0.700000"}, "Far": {"value": "122.000000"}},
        # Lighting for gamma-space shading: LightColor 0.92 (about the square root of Mugello's 0.8), DarkColor 0.08
        # (FM4's dark / light ratio, square-rooted); skyScale 0.8 (0.35 left the sky at luma 60, 1.1 blew the horizon
        # out: 9 % of the pixels clipped; 0.8: sky 175, 1.3 % clipped). LightColor 0.70 with skyScale 1.1 put the
        # ground on the toe again and the grass back to hue 36-37
        "settings_override": {"DarkColor": {"r": "0.080000", "g": "0.080000", "b": "0.087000"},
                              "LightColor": {"r": "0.920000", "g": "0.920000", "b": "0.920000"},
                              "bloomCutoff": {"value": "3.200000"},
                              "skyScale": {"value": "0.800000"}},
        # (The blend masks of FM3's blend effects were kept "read as stored" by `mask_samplers`
        # earlier; fm3_texture_space keeps every texture so, which covers them.)
        "lookahead": (3, 8.0, 100.0),
        # pre-race: per ribbon FM3's first wide high vista (prerace_pick), then FM4 Mugello ribbon 0's car cuts with
        # the car 30 m past the start line
        "prerace": {"vistas": "auto", "donor": ("Mugello", 0), "at": 30.0, "at_start_line": True},
        "map": None,
    },
    # Le Mans Bugatti as a whole FM3 environment of its own (replaces the hybrid pack
    # 4d53091054001005 on FM4's Le Mans, fm3track.py "bugatti"): FM3's Le Mans environment with
    # its Bugatti layout (FM3 track 102, ribbon 0), under a new name so it does not shadow
    # FM4's Le Mans files. Being a new environment it is outside World Tourer (accepted).
    "lemansbugatti": {
        # env_id 64 (was 14, which is FM4's PhysicsTrack - Test Track / Benchmark - in the
        # Launch Track Pack): see fm3track.ENV_PORTS. Hosted under Le Mans (host_env), the
        # pack has no Environments row: the id names only the environment's strings.
        "env": "LeMansBugatti", "src": "LeMans", "env_id": 64, "offer": 4104, "package": "4d53091054001008",
        "display": "FM3 environment: Le Mans - Bugatti Circuit",
        "fm3": fm3track.FM3_DISC,
        "tracks": OrderedDict({102: (0, 0, False)}),
        "base_ribbons": [0],
        "thumb": "LeMansBugatti",
        "env_row_from": 8,                # FM3's Environments row (Le Mans) the new row is made from
        # the names (no FM3 text for a new environment): the same in every language, the location FM3's
        "names": {"DisplayName": "Le Mans - Bugatti Circuit", "ShortDisplayName": "Le Mans Bugatti"},
        "etod_id": 37,                    # EnvironmentTimeOfDay: the next free id after FM4's 0..36
        "etod_donor_env": 8,
        "donor_track": 100,
        "settings_donor": "LeMans",
        # FM3's textures read as FM3 reads them and FM3's fog switched on, as Positano (21.5); the
        # lighting re-tuned against FM4's own Circuit de la Sarthe on the 1,285 m of road the two share (the same
        # spots and camera, Bugatti m 850-1150): ground luma p5/25/50/75/95 35 / 78 / 116 / 160 / 185 against La
        # Sarthe's 41 / 86 / 131 / 161 / 212 (was 15 / 40 / 67 / 155 / 198)
        "fm3_texture_space": True,
        "fog_clamp_near": True,
        # FM4 Le Mans' fog for FM3's effects, as Positano's: clamp 0.7 (Near), Far 122 (slope 0.03 / 121.3 = 2.5e-4 per
        # m with Le Mans' FarDensity 0.03, FM4's own density, unchanged), the colour the square root of Le Mans' 0.1 /
        # 0.3 / 0.5
        "fog_override": {"Color": {"r": "0.316000", "g": "0.548000", "b": "0.707000"},
                         "Near": {"value": "0.700000"}, "Far": {"value": "122.000000"}},
        # Lighting for gamma-space shading: LightColor 1.0 (the square root of Le Mans' 1.0), DarkColor 0.12; skyScale
        # 1.0 for FM3's dome (0.7 left it at luma 126 against La Sarthe's 188; 1.2 clipped 10 % of the pixels; 1.0:
        # 147, 0.8 % clipped). The brighter sky lowers the auto exposure: with it LightColor 0.92 / DarkColor 0.10
        # left the darkest quarter 16 levels under La Sarthe's (p25 70 against 86)
        "settings_override": {"DarkColor": {"r": "0.120000", "g": "0.120000", "b": "0.130000"},
                              "LightColor": {"r": "1.000000", "g": "1.000000", "b": "1.000000"},
                              "skyScale": {"value": "1.000000"}},
        # pre-race: FM3's #1, high over the Ford chicanes panning to the start straight (ferris wheel, grandstands;
        # wide, 36 degrees). (the hybrid's pick) is a 16-degree telephoto onto the grandstands' side with the grid
        # cars far off at low detail. Then FM4 Le Mans ribbon 1's car
        # cuts with the car 30 m past the start line
        "prerace": {"vistas": [1], "donor": ("LeMans", 1), "at": 30.0},
        "map": None,                      # no World Tour pin of its own (Le Mans has one)
        # far objects popped in: New York's look-ahead [20.4]
        "lookahead": (3, 8.0, 100.0),
        # Bugatti under Le Mans: the Tracks row stays in FM4's Le Mans environment (the third
        # Le Mans layout in Free Play, World Tourer as Le Mans), only its MediaName names this pack's folder; the
        # track loader takes the folder from Tracks.MediaName. No Environments row, no offer,
        # no environment art; the UI keeps the hybrid's names and pictures.
        "host_env": 8,
        "host_track_cols": {"SatImageName": "100", "IsRealWorld": 1,
                            "MiniRibbonPath": "GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Mini_Track_Ribbons\\RIB_LeMans1.tga"},
        # World Tour's satellite ribbon for the layout: FM4 La Sarthe's (as the hybrid had it)
        "host_files": {"media/UI/Textures/UI4/World_Tour/SAT_RIBBONS/RIB_LeMans1.xds":
                       "ui4/world_tour/sat_ribbons/rib_lemans2.xds"},
    },
})


def src_env(cfg):
    """The FM3 environment the files come from (the new environment's name when it is a new name)."""
    return cfg.get("src", cfg["env"])


def renamed(name, old, new):
    """A file name with the FM3 environment's name `old` (any case, at the start) as `new`."""
    return new + name[len(old):] if name.lower().startswith(old.lower()) else name


# -- render archive -----------------------------------------------------------------------------------
def fm4_effects():
    """{lower-case shaders/track/<name>.fxobj: bytes} over every FM4 environment's bin.zip (test stand-ins)."""
    out = {}
    for z in sorted(Path(fm3track.FM4_MEDIA, "tracks").glob("*/bin.zip")):
        f = FZip(z)
        for i in f.infos():
            n = i.filename.lower()
            if n.endswith(".fxobj") and n not in out:
                out[n] = f.read(i, check=False)
    return out


def art_dir(cfg):
    """data\\art\\fm3tracks\\<env>: originals\\ (the `art` command's exports) and replacements\\ (PNGs the player
    makes, packed instead of the original of the same name). Under FM4_DATA (FM4ever Setup's staging) the
    staging's copy: the art that ships with setup (convert_sources.py prepare --tracks)."""
    return Path(os.environ.get("FM3ENV_ART_DIR") or fm3track.DATA / "art" / "fm3tracks" / cfg["env"].lower())


def fm3_textures(cfg):
    """{lower-case name: info} of FM3's bin.zip for this environment, and the zip."""
    z = FZip(ci(cfg["fm3"], "Tracks", src_env(cfg), "bin.zip"))
    return z, {i.filename.lower(): i for i in z.infos()}


def export_texture(cfg, stem, tex=None):
    """FM3's texture <stem> (_0x<id>) as the `art` command exports it: its base level, H x W x 4 uint8 RGBA; None when
    FM3's archive has no such texture. tex: fm3_textures(cfg), when already open."""
    z, names = tex or fm3_textures(cfg)
    hf = _homespace_floor()
    low = stem.lower()
    if low + ".bix" in names and low + "_b.bix" in names:
        b1, bb1 = bix0_to_bix1(z.read(names[low + ".bix"], check=False), z.read(names[low + "_b.bix"], check=False))
        t = hf.read_bix_bytes(b1, bb1)
        w, h, lin = hf.bix_levels(t)[0]
        return np.ascontiguousarray(hf.decode_level(t["format"], w, h, lin))
    if low + ".bin" in names:
        return np.ascontiguousarray(caff_decode(z.read(names[low + ".bin"], check=False))[0])
    return None


def ensure_originals(cfg, rep, stems=()):
    """originals\\_0x<id>.png for every replacements\\_0x<id>.png (and every one of `stems`: the repaints FM4ever Setup
    ships as patches) that has none, exported from FM3's bin.zip as the `art` command does (base level, RGBA).
    open_replacement takes an opaque replacement's alpha (FM3's glow / gloss mask) from it, and a repaint's patch goes
    over it; FM4ever Setup ships neither FM3's textures nor the repaints, so on a player's PC they are made from the
    player's own FM3 files here. Nothing is written when every original is there (the dev
    tree)."""
    from PIL import Image
    rdir, odir = art_dir(cfg) / "replacements", art_dir(cfg) / "originals"
    want = sorted({p.stem for p in rdir.glob("_0x*.png")} | set(stems))
    want = [s for s in want if not (odir / f"{s}.png").is_file()]
    if not want:
        return
    tex = fm3_textures(cfg)
    odir.mkdir(parents=True, exist_ok=True)
    for stem in want:
        rgba = export_texture(cfg, stem, tex)
        if rgba is None:
            log(rep, f"  {stem}.png: FM3's archive has no such texture: no original")
            continue
        Image.fromarray(rgba, "RGBA").save(odir / f"{stem}.png")
        log(rep, f"  originals\\{stem}.png: exported from FM3's archive (the replacement's mask, the repaint's base)")


def _art_tools():
    """scripts\\art's track_art_patch and unmatte_logo (numpy + Pillow)."""
    sys.path.insert(0, str(ROOT / "scripts" / "art"))
    import track_art_patch
    import unmatte_logo
    return track_art_patch, unmatte_logo


LOGO_FOLDERS = ("Track_Logos", "Track_Logos_SM", "Track_Logos_Kinect")


def logo_rel(cfg, folder):
    """A logo size's replacement PNG under art_dir (the `art` export's naming)."""
    return f"replacements/ui/UI4/Logos/{folder}/{folder.lower()}__L_TRK_{cfg['thumb']}.png"


def made_logos(cfg):
    """{art_dir-relative path: RGBA image}: the environment's three logo sizes made from FM3's own L_TRK_<FM3 thumb>
    (FM3 disc 1's UI zip) by cfg["logo"]'s recipe (unmatte_logo.logo_set)."""
    from PIL import Image
    import xds as xdsmod
    _tap, ul = _art_tools()
    z3, idx3 = fm3_ui()
    t3 = cfg.get("fm3_thumb", cfg["thumb"])
    w, h, rgba = xdsmod.Xds(z3.read(idx3[f"ui4/logos/track_logos/l_trk_{t3}.xds".lower()])).decode_rgba()
    imgs = ul.logo_set(Image.frombytes("RGBA", (w, h), bytes(rgba)), cfg["logo"])
    return {logo_rel(cfg, f): imgs[f] for f in LOGO_FOLDERS}


def ensure_art(cfg, rep):
    """The player's art FM4ever Setup ships without FM3's pixels, made into replacements\\ on the
    player's PC from their own FM3 files: the logos by cfg["logo"]'s recipe from FM3's own logo (made_logos), and
    every image of patches\\patches.json (stage-art: the player's repaints, a retouched logo) as its patch over FM3's
    texture (originals\\, exported here) or over the made logo. Each comes out as the developer's PNG, pixel for
    pixel (the patch checks it). Nothing is made where the PNG is there (the dev tree)."""
    from PIL import Image
    adir = art_dir(cfg)
    pdir = adir / "patches"
    index = json.loads((pdir / "patches.json").read_text(encoding="utf-8")) if (pdir / "patches.json").is_file() else {}
    ensure_originals(cfg, rep, [Path(k).stem for k, m in index.items() if m.get("base") == "fm3"])
    made = None
    if cfg.get("logo") and any(not (adir / logo_rel(cfg, f)).is_file() for f in LOGO_FOLDERS):
        made = made_logos(cfg)
        for rel, img in made.items():
            if not (adir / rel).is_file() and rel not in index:
                (adir / rel).parent.mkdir(parents=True, exist_ok=True)
                img.save(adir / rel)
                log(rep, f"  {rel}: made from FM3's own logo")
    tap = None
    for rel, meta in sorted(index.items()):
        dst = adir / rel
        if dst.is_file():
            continue
        tap = tap or _art_tools()[0]
        if meta.get("base") == "logo":
            made = made or made_logos(cfg)
            base = np.asarray(made[rel].convert("RGBA"))
        else:
            base = np.asarray(Image.open(adir / "originals" / Path(rel).name).convert("RGBA"))
        try:
            img = tap.read(pdir, Path(rel).stem, base, meta)
        except ValueError as e:
            raise SystemExit(f"{rel}: {e}")
        dst.parent.mkdir(parents=True, exist_ok=True)
        img.save(dst)
        log(rep, f"  {rel}: the player's patch over FM3's {'logo' if meta.get('base') == 'logo' else 'texture'} "
                 f"({meta['pixels']} pixels)")


def stage_art(args):
    """The patches FM4ever Setup ships in place of the player's images drawn over FM3's art, into
    <out>\\art\\fm3tracks\\<env>\\patches: for every repaint convert_manifest.json's track_art lists ("patched"), its
    patch over FM3's texture as the build exports it from FM3's files here; for every logo the build makes ("made"),
    a patch only when the PNG is not what the recipe makes (a retouch). patches.json indexes them. Run in the dev
    tree (data\\art\\fm3tracks\\<env>, data\\fm3); only changed files are written; stale ones removed."""
    from PIL import Image
    tap, _ul = _art_tools()
    cfg = ENVS[args.env]
    art = json.loads((ROOT / "scripts" / "data" / "convert_manifest.json").read_text(encoding="utf-8")) \
        .get("track_art", {}).get(args.env, {})
    adir = art_dir(cfg)
    pdir = Path(args.out) / Path(art.get("dir", adir.relative_to(fm3track.DATA).as_posix())) / "patches"
    index, keep = {}, set()
    tex = fm3_textures(cfg) if art.get("patched") else None
    for rel in art.get("patched", []):
        base = export_texture(cfg, Path(rel).stem, tex)
        if base is None:
            raise SystemExit(f"{rel}: FM3's archive has no such texture")
        try:
            index[rel] = tap.write(pdir, Path(rel).stem, base, Image.open(adir / rel), {"base": "fm3"})
        except ValueError as e:
            raise SystemExit(f"{rel}: {e} (a repaint of another size than FM3's texture can't be a patch)")
    made = made_logos(cfg) if art.get("made") else {}
    for rel in art.get("made", []):
        have = Image.open(adir / rel)
        if have.mode == "RGBA" and have.size == made[rel].size and have.tobytes() == made[rel].tobytes():
            continue
        try:
            index[rel] = tap.write(pdir, Path(rel).stem, np.asarray(made[rel]), have, {"base": "logo"})
        except ValueError as e:
            raise SystemExit(f"{rel}: {e} (the logo is not the recipe's size)")
    for rel in index:
        keep |= {f"{Path(rel).stem}.values.png", f"{Path(rel).stem}.select.png"}
    if index:
        tap.save_index(pdir, index)
        keep.add(tap.INDEX)
    for p in sorted(pdir.glob("*")) if pdir.is_dir() else []:
        if p.is_file() and p.name not in keep:
            p.unlink()
    painted = sum(m["painted"] for m in index.values())
    print(f"{args.env}: {len(index)} patches ({sum(m['pixels'] for m in index.values())} pixels, {painted} painted), "
          f"{len(art.get('made', [])) - sum(1 for r in index if r in art.get('made', []))} logos made by recipe -> {pdir}")
    return 0


def _homespace_floor():
    sys.path.insert(0, str(ROOT / "scripts" / "homespace"))
    import homespace_floor as hf
    return hf


def open_replacement(png, rep):
    """The player's replacement PNG as RGBA. A PNG without transparency (no alpha, or alpha opaque everywhere) keeps
    the original texture's alpha (originals\\<name>.png, from the `art` command): FM3's track textures often use
    alpha as a lighting / glow / gloss mask, not as transparency, and Photoshop writes layer transparency there and
    blanks the colour under it (seen on _0x0000050b) - so the colour is saved flat."""
    from PIL import Image
    img = Image.open(png)
    opaque = "A" not in img.getbands() or img.getchannel("A").getextrema() == (255, 255)
    img = img.convert("RGBA")
    orig = png.parent.parent / "originals" / png.name
    if opaque and orig.is_file():
        a = Image.open(orig).convert("RGBA").getchannel("A")
        if a.size != img.size:
            a = a.resize(img.size, Image.LANCZOS)
        img.putalpha(a)
        log(rep, f"  {png.name}: no transparency in the PNG: the original's alpha (mask) kept")
    return img


def replace_texture(bix1, bix1_b, png, rep):
    """(.bix, _B.bix) of a streamed texture with its pixels from `png` (RGBA; resized to the texture's size if it
    differs), encoded in the texture's own format with box-filtered mips (homespace_floor.bix_from_image)."""
    from PIL import Image
    hf = _homespace_floor()
    t = hf.read_bix_bytes(bix1, bix1_b)
    img = open_replacement(png, rep)
    w, h = img.size
    if (w, h) != (t["width"], t["height"]) and w * t["height"] == h * t["width"] and w > t["width"] \
            and (w & (w - 1)) == 0 and (h & (h - 1)) == 0:
        # a larger picture of the same aspect (powers of two): the texture grows, a full mip chain (the game reads the
        # streamed file's own header; the 32-pixel resident copy stays)
        log(rep, f"  {png.name}: {w}x{h}, larger than FM3's {t['width']}x{t['height']}: packed at {w}x{h}")
        return hf.bix_from_image(hf.bix_template(t, w, h), np.asarray(img, dtype=np.float64))
    if img.size != (t["width"], t["height"]):
        log(rep, f"  {png.name}: {img.size[0]}x{img.size[1]} resized to the texture's {t['width']}x{t['height']}")
        img = img.resize((t["width"], t["height"]), Image.LANCZOS)
    return hf.bix_from_image(t, np.asarray(img, dtype=np.float64))


def _caff_parts(d):
    """(record offset, format, endian, width, height, gpu data offset) of a CAFF single texture (_0x<id>.bin)."""
    o = d.find(b"texture\x00")
    if o < 0:
        raise ValueError("no CAFF texture record")
    fw = struct.unpack_from(">I", d, o + 0x18)[0]
    w, h = struct.unpack_from(">HH", d, o + 0x24)
    gsz = struct.unpack_from(">I", d, 0x88)[0]
    return o, fw & 0x3F, (fw >> 6) & 3, w, h, len(d) - gsz


def caff_decode(d):
    """(RGBA array, width, height, format) of a CAFF single texture's base level."""
    import xds
    hf = _homespace_floor()
    _o, fmt, endian, w, h, g = _caff_parts(d)
    bpb, _ = hf.BLOCK[fmt]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    need = xds.align(wb, 32) * xds.align(hb, 32) * bpb
    raw = xds.endian_swap(d[g:g + need], endian)
    lin = xds.untile(bytes(raw) + bytes(max(0, need - len(raw))), wb, hb, xds.align(wb, 32), bpb)
    return hf.decode_level(fmt, w, h, lin), w, h, fmt


def caff_replace(d, png, rep):
    """A CAFF single texture with its base level from `png` (resized to the texture's size) in its own format, and
    one mip level (FM3's mip tail is packed in a layout we do not write; a sign seen up close needs no mips)."""
    import xds
    from PIL import Image
    hf = _homespace_floor()
    o, fmt, endian, w, h, g = _caff_parts(d)
    img = open_replacement(png, rep)
    if img.size != (w, h):
        log(rep, f"  {png.name}: {img.size[0]}x{img.size[1]} resized to the texture's {w}x{h}")
        img = img.resize((w, h), Image.LANCZOS)
    bpb, _ = hf.BLOCK[fmt]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    need = xds.align(wb, 32) * xds.align(hb, 32) * bpb
    raw = bytearray(xds.endian_swap(d[g:g + need], endian))
    xds.tile_into(raw, hf.encode_level(fmt, np.asarray(img, dtype=np.float64)), wb, hb, xds.align(wb, 32), bpb)
    out = bytearray(d)
    out[g:g + need] = xds.endian_swap(raw, endian)
    out[o + 0x30] = 1                                       # mip levels: 1
    return bytes(out)


def export_art(args):
    """The `branding` textures as PNGs (RGBA, base level, native size) into data\\art\\fm3tracks\\<env>\\originals."""
    from PIL import Image
    cfg = ENVS[args.env]
    hf = _homespace_floor()
    out = art_dir(cfg) / "originals"
    out.mkdir(parents=True, exist_ok=True)
    (art_dir(cfg) / "replacements").mkdir(exist_ok=True)
    z = FZip(ci(cfg["fm3"], "Tracks", src_env(cfg), "bin.zip"))
    names = {i.filename.lower(): i for i in z.infos()}
    lines = []
    for tid, where in cfg.get("branding", {}).items():
        stem = f"_0x{tid:08x}"
        if stem + ".bix" in names:
            b1, bb1 = bix0_to_bix1(z.read(names[stem + ".bix"], check=False), z.read(names[stem + "_b.bix"], check=False))
            t = hf.read_bix_bytes(b1, bb1)
            w, h, lin = hf.bix_levels(t)[0]
            rgba, fmt = hf.decode_level(t["format"], w, h, lin), t["format"]
        else:
            rgba, w, h, fmt = caff_decode(z.read(names[stem + ".bin"], check=False))
        Image.fromarray(rgba.copy(), "RGBA").save(out / f"{stem}.png")
        kind = {18: "DXT1", 20: "DXT5", 59: "DXT5A"}.get(fmt, f"format {fmt}")
        lines.append(f"{stem}.png  {w}x{h}  {kind}: {where}")
        print(lines[-1])
    # the UI art: FM3's own (originals\\ui, every FM3 file for this environment), FM4 Le Mans' as a style reference
    # (originals\\maps\\fm4-reference), and the replacements\\ui tree with an empty folder per FM4 slot
    import xds as xdsmod
    z3, idx3 = fm3_ui()
    t3 = cfg.get("fm3_thumb", cfg["thumb"]).lower()
    ui = out / "ui"
    ui.mkdir(exist_ok=True)
    for k, info in idx3.items():
        stem = k.rsplit("/", 1)[-1]
        if k.endswith(".xds") and (f"rib_{t3}" in stem or f"l_trk_{t3}" in stem or stem.startswith(t3)):
            w, h, rgba = xdsmod.Xds(z3.read(info)).decode_rgba()
            dst = (out / "maps" if "ribbon" in k else ui) / (k.split("/")[-2] + "__" + info.filename.split("/")[-1][:-4] + ".png")
            dst.parent.mkdir(exist_ok=True)
            xdsmod.write_png(str(dst), w, h, rgba)
    tz, tidx = fm3track.tex_zip()
    ref = out / "maps" / "fm4-reference"
    ref.mkdir(parents=True, exist_ok=True)
    for k, info in tidx.items():
        if "lemans" in k.rsplit("/", 1)[-1] and ("logos/" in k or "track_images" in k or "world_tour" in k):
            w, h, rgba = xdsmod.Xds(tz.read(info)).decode_rgba()
            xdsmod.write_png(str(ref / (k.split("/")[-2] + "__" + k.split("/")[-1][:-4] + ".png")), w, h, rgba)
    for folder, pat, _t, _s in UI_SLOTS:
        (art_dir(cfg) / "replacements" / "ui" / Path(folder)).mkdir(parents=True, exist_ok=True)
    (out / "README.txt").write_text(f"FM3 {cfg['display'].split(': ')[-1]} textures with Forza Motorsport 3 branding "
                                    "(fm3env.py art).\r\n"
                                    "A PNG of the same name in ..\\replacements is packed instead (same size; "
                                    "alpha kept: on the glow signs it is the glow mask).\r\n\r\n"
                                    + "\r\n".join(lines) + "\r\n", encoding="utf-8")
    return 0


def flip_u(d, part_i, mat):
    """FM3 render object bytes with the diffuse u (the first uv pair, s16 at vertex offset 16; v is stored negated)
    mirrored on every panel of material `mat` in part `part_i` that reads mirrored: viewed from its front (the vertex
    normal; LH, y up), u runs to the viewer's left while v runs down. Each connected panel's u range is flipped in
    place. FM3 mapped some double-sided sign panels the same way on both sides, so one side reads backwards
    (registry `flip_u`). Returns (bytes, panels flipped)."""
    import track_mesh as tm
    P = tm.parse(d)[part_i]
    st, v0 = P["stride"], P["vstart"]
    out = bytearray(d)
    pos = tm.positions(d, P)

    def normal(i):
        w = struct.unpack_from(">I", d, v0 + i * st + 12)[0]
        return np.array([((w >> (10 * k)) & 0x3FF) - (1024 if (w >> (10 * k)) & 0x200 else 0) for k in range(3)], float)

    def uv(i):
        return np.array(struct.unpack_from(">2h", d, v0 + i * st + 16), float)
    tris = [t for s in P["subs"] if s["mat_index"] == mat for t in tm.tris(s["prim"], s["idx"])]
    parent = {}

    def find(i):
        while parent.setdefault(i, i) != i:
            i = parent[i]
        return i
    for a, b, c in tris:
        for x in (b, c):
            parent[find(x)] = find(a)
    votes = {}
    for a, b, c in tris:
        n = normal(a)
        if np.linalg.norm(n) < 1 or abs(n[1]) > 0.5 * np.linalg.norm(n):
            continue
        n /= np.linalg.norm(n)
        e1, e2, du1, du2 = pos[b] - pos[a], pos[c] - pos[a], uv(b) - uv(a), uv(c) - uv(a)
        det = du1[0] * du2[1] - du1[1] * du2[0]
        if abs(det) < 1e-9:
            continue
        dpdu = (e1 * du2[1] - e2 * du1[1]) / det
        dpdv = (e2 * du1[0] - e1 * du2[0]) / det
        su, sv = np.dot(dpdu, np.cross([0, 1, 0], -n)), dpdv[1]
        g = find(a)
        votes[g] = votes.get(g, 0) + (1 if (su < 0) != (sv < 0) else -1)
    groups = {}
    for i in list(parent):
        groups.setdefault(find(i), []).append(i)
    k = 0
    for g, verts in groups.items():
        if votes.get(g, 0) <= 0:
            continue
        us = [struct.unpack_from(">h", d, v0 + i * st + 16)[0] for i in verts]
        lo, hi = min(us), max(us)
        for i, u in zip(verts, us):
            struct.pack_into(">h", out, v0 + i * st + 16, lo + hi - u)
        k += 1
    return bytes(out), k


def scale_ps(d, glow=1.0, refl=1.0, per_model=None):
    """A translated render object with its materials' pixel-shader constant c360_0 (PS c0) scaled [
    19.10, xsd of FM3's effects]: the self-illumination of the *_glow* effects (1 + alpha * c0.x; in the *_refl_glow*
    ones c0.x is the reflection and the glow is c0.w) by `glow`, the cube-map reflection of the *_refl* effects
    (c0.x) by `refl`; `per_model` {material index: (component, factor)} on top. The constants sit in the material
    record and in the draw blocks as type-0 writes of register 0x4400; a vector several materials share is changed
    only where they all change it the same way. Returns (bytes, draw-block writes changed)."""
    mats, _names, _e = rc.materials(d)
    target = {}
    conflict = set()
    for mi, m in enumerate(mats):
        if len(m["ps"]) < 16:
            continue
        c0 = m["ps"][:16]
        v = list(struct.unpack(">4f", c0))
        sh = m["shader"]
        if "glow" in sh:
            v[3 if "refl" in sh else 0] *= glow
        if "refl" in sh:
            v[0] *= refl
        if per_model and mi in per_model:
            comp, f = per_model[mi]
            v[comp] *= f
        nv = struct.pack(">4f", *v)
        if c0 in target and target[c0] != nv:
            conflict.add(c0)
        target[c0] = nv
    out = bytearray(d)
    n = 0
    for c0, nv in target.items():
        if nv == c0 or c0 in conflict:
            continue
        i = out.find(c0)
        while i >= 4:
            w = struct.unpack_from(">I", out, i - 4)[0]
            if w >> 30 == 0 and w & 0x7FFF == 0x4400:      # a type-0 write starting at PS c0 (blocks are unaligned)
                out[i:i + 16] = nv
                n += 1
            i = out.find(c0, i + 1)
        for m in mats:                          # the material records
            if m["ps"][:16] == c0:
                at = d.find(m["ps"], m["at"])
                if at >= 0:
                    out[at:at + 16] = nv
    return bytes(out), n


def scale_ps_shader(d, rules):
    """A translated render object with the pixel-shader constants of its materials of the effects in `rules`
    ({effect name: {(register, component): factor}}) scaled, in the material records and in the draw blocks'
    type-0 writes of PS c0 onwards (register 0x4400). Returns (bytes, writes changed)."""
    mats, _names, _e = rc.materials(d)
    out = bytearray(d)
    n = 0
    for m in mats:
        r = rules.get(m["shader"].lower())
        if not r or len(m["ps"]) < 16:
            continue
        v = list(struct.unpack(f">{len(m['ps']) // 4}f", m["ps"]))
        for (reg, comp), f in r.items():
            if 4 * reg + comp < len(v):
                v[4 * reg + comp] *= f
        old, new = m["ps"], struct.pack(f">{len(v)}f", *v)
        i = out.find(old)
        while i >= 4:
            w = struct.unpack_from(">I", out, i - 4)[0]
            if w >> 30 == 0 and w & 0x7FFF == 0x4400:
                out[i:i + len(new)] = new
                n += 1
            i = out.find(old, i + 1)
        at = out.find(old, m["at"])
        if at >= 0:
            out[at:at + len(new)] = new
    return bytes(out), n


def fog_clamp_from_near(d):
    """An FM3 compiled effect (.fxobj) with its vertex shader's fog clamp read from the fog's Near instead of
    c241.w. FM3's vertex shaders fog linearly, (distance - c241.x) * c241.y + c241.z, clamped at c241.w; FM4 fills
    c241.w with its own exponential fog's density (FarDensity / 100, 0.00017 on Amalfi), so FM3's objects drew
    with no fog at all. The clamp's ALU instruction (`min oN.x, rM, c241.wwww`: vector op min, source 2 = constant
    241, swizzle .wwww 0x1B, an export) takes swizzle .xxxx (0x6C): the clamp is then Near, which the environment
    sets to the clamp it wants (FM4's own shaders read c241.x only as the fog's start, so a Near under 1 m changes
    them by under a metre). Returns (bytes, instructions changed)."""
    out = bytearray(d)
    n = 0
    for o in range(0, len(out) - 12, 4):
        d0, d1, d2 = struct.unpack_from(">III", out, o)
        if ((d2 >> 24) & 0x1F) == 3 and ((d2 >> 8) & 0xFF) == 241 and not (d2 >> 30) & 1 and (d2 >> 31) & 1 \
                and (d0 >> 15) & 1 and (d0 >> 16) & 1 and ((d1 >> 8) & 0xFF) == 0x1B:
            struct.pack_into(">I", out, o + 4, (d1 & ~0xFF00) | (0x6C << 8))
            n += 1
    return bytes(out), n


def mask_textures(cfg, src, names):
    """{texture id} bound to the blend-mask samplers of FM3's blend effects (cfg["mask_samplers"]: {effect: [sampler
    index]}): through every render object's materials (their samplers index the model's .pvs texture list) over
    every base ribbon's .pvs."""
    want = {k.lower(): set(v) for k, v in cfg.get("mask_samplers", {}).items()}
    if not want:
        return set()
    model_tex = {}
    for b in cfg["base_ribbons"]:
        d = ci(cfg["fm3"], "Tracks", src_env(cfg), f"Ribbon_{b:02d}", f"{src_env(cfg)}_{b:02d}.pvs").read_bytes()
        r = fm3track._Rd(d)
        r.take("III"); r.take("HH")
        for _ in range(r.take("I")):
            r.vec("H"); r.vec("H"); r.vec("I"); r.vec("B")
        nt = r.take("I")
        ids = [struct.unpack_from(">I", d, r.o + 28 * q)[0] for q in range(nt)]
        r.o += 28 * nt
        for _ in range(r.take("I")):
            r.string()
        ni = r.take("I")
        r.o += 56 * ni
        for m in range(r.take("I")):
            t = r.vec("I")
            r.vec("I"); r.take("16f"); r.take("4f")
            model_tex.setdefault(m, [ids[i] for i in t])
    out = set()
    for low, info in names.items():
        p = low.split(".")
        if len(p) != 4 or p[2] != "rmb" or not p[1].isdigit() or int(p[1]) not in model_tex:
            continue
        try:
            mats, _n, _e = rc.materials(src.read(info, check=False))
        except (ValueError, struct.error):
            continue
        tex = model_tex[int(p[1])]
        for m in mats:
            for si in want.get(m["shader"].lower(), ()):
                if si < len(m["samplers"]) and 0 <= m["samplers"][si] < len(tex):
                    out.add(tex[m["samplers"][si]])
    return out


def convert_archive(cfg, dest, rep, effects="fm3"):
    """FM3's bin.zip -> FM4's: every render object translated, every BIX0 texture BIX1, the rest as it is.
    Writes the stored zip `dest`. effects="fm4": FM4's compiled effect of the same name where one exists
    (test)."""
    fx4 = fm4_effects() if effects == "fm4" else {}
    src = FZip(ci(cfg["fm3"], "Tracks", src_env(cfg), "bin.zip"))
    names = {i.filename.lower(): i for i in src.infos()}
    st = Counter()
    linear = set(cfg.get("linear_textures", ())) | mask_textures(cfg, src, names)
    ents = []
    for low, info in sorted(names.items()):
        if low.endswith("_b.bix"):
            continue
        data = src.read(info, check=False)
        if low.endswith(".rmb.bin"):
            num = low.split(".")[1]
            for part_i, mat in cfg.get("flip_u", {}).get(int(num) if num.isdigit() else -1, []):
                data, k = flip_u(data, part_i, mat)
                st[f"sign panels with u mirrored back (flip_u)"] += k
            data = rc.translate_v4(data)
            st["render objects translated"] += 1
            if cfg.get("ps_shader_scale"):
                data, k = scale_ps_shader(data, cfg["ps_shader_scale"])
                if k:
                    st[f"effect constants scaled ({', '.join(cfg['ps_shader_scale'])}, draw-block writes)"] += k
            if cfg.get("glow_scale", 1.0) != 1.0 or cfg.get("refl_scale", 1.0) != 1.0 or cfg.get("ps_scale"):
                data, n = scale_ps(data, cfg.get("glow_scale", 1.0), cfg.get("refl_scale", 1.0),
                                   cfg.get("ps_scale", {}).get(int(num) if num.isdigit() else -1))
                if n:
                    st[f"glow x{cfg.get('glow_scale', 1.0)} / reflection x{cfg.get('refl_scale', 1.0)} "
                       f"(draw-block writes)"] += n
        elif low.endswith(".bix"):
            b_low = low[:-4] + "_b.bix"
            bb = src.read(names[b_low], check=False) if b_low in names else None
            if cfg.get("fm3_texture_space") and data[:4] == b"BIX0":
                # FM3's effects read every texture as stored (format word bits 8-14 0x01) and
                # write no sqrt; FM4's tone map squares the scene, so FM3's shading runs in gamma
                # space, as on FM3. Marked gamma (FM4's convention, for FM4's effects, which sqrt
                # their result) a texture is squared twice: the streamed copies of FM3's art drew
                # with doubled contrast, the resident ones (.stx.bin, FM3's bits) without
                data2, bb2 = b"BIX1" + data[4:], (bb if bb is not None else b"")
                st["textures kept as FM3 reads them (fm3_texture_space)"] += 1
            else:
                data2, bb2 = bix0_to_bix1(data, bb if bb is not None else b"")
            if int(Path(low).stem[3:], 16) in linear:
                # FM3's format-word bits 8-14 (0x01: read as stored, no gamma) kept [22.3]
                fw = struct.unpack_from(">I", data2, 16)[0]
                data2 = data2[:16] + struct.pack(">I", (fw & ~0x7F00) | 0x0100) + data2[20:]
                st["textures kept linear (road detail, blend masks)"] += 1
            rep_png = art_dir(cfg) / "replacements" / f"{Path(low).stem}.png"
            if bb is not None and rep_png.is_file():
                data2, bb2 = replace_texture(data2, bb2, rep_png, rep)
                st["textures replaced from data\\art (PNG)"] += 1
            if bb is not None:
                ents.append((names[b_low].filename, bb2))
                st["textures (pairs) BIX0 -> BIX1"] += 1
            data = data2
        elif low.endswith(".fxobj"):
            if low in fx4:
                data = fx4[low]
                st["compiled effects (.fxobj): FM4's (test)"] += 1
            elif cfg.get("fog_clamp_near"):
                data, k = fog_clamp_from_near(data)
                st["compiled effects (.fxobj): fog clamp from Near (fog_clamp_near)" if k else
                   "compiled effects (.fxobj) as they are (no fog clamp found)"] += 1
            else:
                st["compiled effects (.fxobj) as they are"] += 1
        elif low.startswith("_0x") and low.endswith(".bin") and (art_dir(cfg) / "replacements" / f"{Path(low).stem}.png").is_file():
            data = caff_replace(data, art_dir(cfg) / "replacements" / f"{Path(low).stem}.png", rep)
            st["CAFF textures replaced from data\\art (PNG)"] += 1
        else:
            st[f"other ({Path(low).suffix or low}) as it is"] += 1
        ents.append((info.filename, data))
        p = info.filename.split(".")
        if len(p) == 4 and p[1].lower() == "sky" and low.endswith(".rmb.bin"):
            # FM4 reads a version < 26 .pvs's one extra model (after the models)
            # as render file <model count>: FM3's sky under that number too
            nm = max(pvs_model_count(ci(cfg["fm3"], "Tracks", src_env(cfg), f"Ribbon_{b:02d}",
                                        f"{src_env(cfg)}_{b:02d}.pvs").read_bytes()) for b in cfg["base_ribbons"])
            ents.append((f"{p[0]}.{nm:05d}.rmb.bin", data))
            st[f"sky also as render file {nm}"] += 1
    if src_env(cfg) != cfg["env"]:
        # a new environment name: its render objects and resident textures are read as <env>out.<n>.rmb.bin and
        # <env>.stx.bin (every FM4 environment names them so; the .pvs's stem follows, pvs_rename_stem)
        ents = [(renamed(n, src_env(cfg), cfg["env"]), d) for n, d in ents]
        st[f"files renamed {src_env(cfg)}* -> {cfg['env']}*"] += 1
    dest.parent.mkdir(parents=True, exist_ok=True)
    write_zip(dest, sorted(ents, key=lambda e: e[0].lower()), method=TRACK_ZIP_METHOD)
    check_layout(dest)
    log(rep, f"render archive: {dest.name} {dest.stat().st_size:,} bytes, {len(ents)} entries: {dict(st)}")


# -- database -------------------------------------------------------------------------------------------
def project(pts, nrm, p):
    """(arc length s along the polyline, signed lateral offset (+ right), segment index) of point p (2-D)."""
    P = np.asarray(pts, float)[:, :2]
    a, b = P[:-1], P[1:]
    ab = b - a
    t = np.clip(((p - a) * ab).sum(1) / np.maximum((ab * ab).sum(1), 1e-12), 0, 1)
    q = a + ab * t[:, None]
    d = np.linalg.norm(q - p, axis=1)
    i = int(d.argmin())
    seg = np.linalg.norm(ab, axis=1)
    s = float(seg[:i].sum() + seg[i] * t[i])
    u = ab[i] / max(seg[i], 1e-9)
    right = np.array([u[1], -u[0]])
    return s, float(((p - q[i]) * right).sum()), i, u


GRID_WINDOW = 600      # waypoints (1.2 km) either side of the start line a grid slot is looked for in


def project_heading(P, p, h, near, window=GRID_WINDOW):
    """The point of the AI line nearest p on a pass that runs the way of heading h (unit; cos > 0.3), within `window`
    waypoints of waypoint position `near`. The line wraps from its last waypoint to its first, as the game's
    placement does. (waypoint position i + t, lateral m (+ right), unit direction, distance)"""
    a = P
    ab = np.roll(P, -1, axis=0) - a
    ll = np.maximum((ab * ab).sum(1), 1e-12)
    t = np.clip(((p - a) * ab).sum(1) / ll, 0, 1)
    q = a + ab * t[:, None]
    u = ab / np.sqrt(ll)[:, None]
    n = len(P)
    di = (np.arange(n) - near + n / 2) % n - n / 2
    ok = ((u * h).sum(1) > 0.3) & (np.abs(di) < window)
    if not ok.any():
        return 0.0, 0.0, u[0], math.inf
    d = np.where(ok, np.linalg.norm(q - p, axis=1), np.inf)
    i = int(d.argmin())
    right = np.array([u[i][1], -u[i][0]])
    return i + float(t[i]), float(((p - q[i]) * right).sum()), u[i], float(d[i])


def grid_rows(r3, geo, start=0.0, gid=None):
    """FM4 StartGridPositions (16 slots: back from the start line, right of the line, yaw in degrees) from FM3's
    absolute grid (12 positions and headings, render frame) and the layout's AI line; `start` the layout's
    Tracks.StartLine, `gid` the grid id written (FM3's by default). Returns (rows, the slots placed by the
    start-line rule)."""
    pts = list(zip(geo["fWaypointX"], geo["fWaypointY"]))
    L = sum(math.dist(pts[i - 1], pts[i]) for i in range(1, len(pts)))
    P = np.asarray(pts, float)
    n = len(P)
    out, fixed = [], []
    # FM3's grids hold 8 real slots (8-car races; the last 4 repeat one position); FM4 measures
    # 2 m further back (checked on grids 100 and 160, both games: lateral offsets equal, FM4 =
    # FM3 + 1.9 .. 2.2 m; the 2 m is the line's closing gap this rule leaves out, see below)
    for k in range(8):
        x, z = r3[f"PosX{k}"], r3[f"PosZ{k}"]
        hx, hz = r3[f"HeadingX{k}"], r3[f"HeadingZ{k}"]
        best = None
        for sgn in (-1, 1):                 # render z = -AI y [V]; checked by distance
            s, lat, i, u = project(pts, None, np.array([x, sgn * z]))
            q = np.asarray(pts[i])
            dist = abs(lat)
            if best is None or dist < best[0]:
                best = (dist, s, lat, u, sgn)
        _d, s, lat, u, sgn = best
        back = L - s if s > L / 2 else -s
        h = np.array([hx, sgn * hz])
        yaw = math.degrees(math.atan2(u[0] * h[1] - u[1] * h[0], (u * h).sum()))
        # The game places a slot at lap fraction StartLine - back / (2 x waypoint count) on the line
        # (sub_8247BF40), so a slot is measured back from the layout's own start line, on the
        # pass of the road the car faces along. The rule above measures from waypoint 0 on the nearest pass: right
        # wherever StartLine is 0 and that pass runs the car's way (those rows stay as they were, byte for byte:
        # New York, Positano's full circuits, Sidewinder but one slot); a stage (Positano's B, C, D and their
        # reverses: whole grids 0.8-5.4 km off) or a slot it put on another pass (Sidewinder grid 56's slot 3, 533 m
        # ahead, sideways) takes the start-line rule: the nearest pass that runs the car's way within GRID_WINDOW
        # waypoints of the start, at the game's 2 m a waypoint, the line wrapping from its last waypoint to its first.
        # No + 2.0 there: that was the 2 m closing gap (last waypoint -> first) the rule above leaves out of a slot
        # behind waypoint 0 (FM3's grid 160 on CrownJewel ribbon 9 by the start-line rule = FM4's own rows of grid
        # 160 + 2.00 m, all 8 slots within 0.03 m; the waypoint-0 rule with its + 2.0 within 0.2 m), so a replaced
        # slot lines up with the rows kept beside it (Sidewinder grid 56: 18.58 m, 3.1 m before slot 4 as FM3's pairs).
        hn = h / max(float(np.linalg.norm(h)), 1e-9)
        if start == 0 and float((u * hn).sum()) > 0.3 and abs(back) < 2.0 * GRID_WINDOW:
            out.append([back + 2.0, lat, -yaw])
            continue
        best = None
        for sgn in (-1, 1):
            h = np.array([hx, sgn * hz])
            h = h / max(float(np.linalg.norm(h)), 1e-9)
            pos, lat, u, dist = project_heading(P, np.array([x, sgn * z]), h, start * n)
            if best is None or dist < best[3]:
                best = (pos, lat, u, dist, h)
        pos, lat, u, dist, h = best
        if dist == math.inf:
            raise SystemExit(f"grid {r3['id']} slot {k + 1}: no pass of the AI line runs its way within {GRID_WINDOW} "
                             f"waypoints of the start")
        back = ((start * n - pos) % n) * 2.0
        if back > n:                        # more than half the lap back: ahead of the line
            back -= 2.0 * n
        yaw = math.degrees(math.atan2(u[0] * h[1] - u[1] * h[0], (u * h).sum()))
        out.append([back, lat, -yaw])
        fixed.append(k)
    for k in range(8, 16):                 # FM4 grids have 16 slots: continue the last rows' spacing
        b2, b4 = out[k - 2], out[k - 4]
        out.append([b2[0] + (b2[0] - b4[0]), b2[1], b2[2]])
    return [OrderedDict([("id", r3["id"] if gid is None else gid), ("StartIndex", k),
                         ("MetersBackFromStartLine", round(b, 6)), ("MetersRightOfCenterLine", round(r, 6)),
                         ("Yaw", round(y, 6))])
            for k, (b, r, y) in enumerate(out)], fixed


def turn_rows(seg, tid):
    """TurnSections from the AI .seg corners (every segment that is a turn: iTurnType not 0 / -1), as lap
    fractions of the waypoint count (FM4 authored its own by hand; these follow the AI's corners)."""
    n = seg["iTrackLength"][0]
    out = []
    for a, x, b, ty in zip(seg["iStart"], seg["iApex"], seg["iEnd"], seg["iTurnType"]):
        if ty in (0, -1):
            continue
        out.append(OrderedDict([("TrackId", tid), ("Begin", round(a / n, 3)), ("End", round(b / n, 3)),
                                ("Apex", round(x / n, 3))]))
    return out


def fm3_db(cfg):
    """FM3's database for this environment: the disc's, plus the rows of an FM3 content pack's db patch
    (cfg["fm3_db"]: Sidewinder's rows are only in its pack's 5005_merge.slt)."""
    return fm3track.fm3_ro(cfg.get("fm3_db"))


def env_rows(cfg, rep, borrowed):
    f3, f4 = fm3_db(cfg), ro(fm3track.FM4_DB)
    out = OrderedDict()
    eid = cfg["env_id"]
    port = next((p for k, p in fm3track.ENV_PORTS.items() if ENVS.get(k) is cfg), None)
    if port is not None and port["env_id"] != eid:
        raise SystemExit(f"environment id {eid} here, {port['env_id']} in fm3track.ENV_PORTS (the strings')")
    if eid in fm3track.FM4_PACK_ENVS:
        raise SystemExit(f"environment id {eid} is FM4's {fm3track.FM4_PACK_ENVS[eid]}")
    if cfg.get("host_env"):
        return host_rows(cfg, f3, f4, rep, borrowed)
    if f4.execute("SELECT 1 FROM Environments WHERE Id=?", (eid,)).fetchone():
        raise SystemExit(f"FM4 already has Environments row {eid}")
    e3 = rows(f3, "SELECT * FROM Environments WHERE Id=?", (cfg.get("env_row_from", eid),))[0]
    cols = [r[1] for r in f4.execute("PRAGMA table_info(Environments)")]
    env = OrderedDict((c, e3.get(c)) for c in cols)
    env["Id"], env["MediaName"] = eid, cfg["env"]
    # the string columns name IDS_<column>_<id> of Environments.str (FM3's rows hash the same way)
    for c in ("DisplayName", "ShortDisplayName", "Location", "Description"):
        env[c] = "_&%d" % (fm3track.key_hash("Environments") << 16 | fm3track.key_hash(f"IDS_{c}_{eid}"))
    env["ThumbImageName"] = cfg["thumb"]
    env["ImagePath"] = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos\\L_TRK_{cfg['thumb']}.tga"
    if cfg.get("map"):
        env["ShowOnMap"] = 1
        env["MapX"], env["MapY"] = cfg["map"]
    else:
        env["ShowOnMap"], env["MapX"], env["MapY"] = 0, 0.0, 0.0
    out["Environments"] = [env]
    log(rep, f"Environments {eid} '{cfg['env']}': FM3's row of {cfg.get('env_row_from', eid)} + Description (FM3's "
             f"location text), World Tour pin {cfg.get('map')}")
    donor = rows(f4, "SELECT * FROM EnvironmentTimeOfDay WHERE EnvironmentId=?", (cfg["etod_donor_env"],))[0]
    etod = OrderedDict(donor)
    etod["Id"], etod["EnvironmentId"] = cfg["etod_id"], eid
    out["EnvironmentTimeOfDay"] = [etod]
    borrowed.append(f"EnvironmentTimeOfDay: temperature, description and icon of FM4 environment {cfg['etod_donor_env']}'s row")
    # ownership: one offer, mounted by this package (Launch Track Pack)
    offer = 0x4D53091000000000 | cfg["offer"]
    out["ContentOffers"] = [OrderedDict([
        ("ID", f"{offer:016X}"), ("OfferId", offer), ("DisplayName", env["DisplayName"]),
        ("Description", env["Description"]), ("PubOfferingID", cfg["offer"]), ("LicenseLevel", 1), ("LicenseMask", 0),
        ("IsDLC", 1), ("ImagePath", ""), ("ThumbPath", ""), ("IsInstalled", 0), ("IsPurchased", 0), ("IsVIP", 0),
        ("Hidden", 1), ("IsALaCarte", 0), ("SeasonPassOffer", 0)])]
    # the pack's own id (FM4 disc's MAX(Id) + 1 + offer ran into the car ports' car id x 10)
    out["ContentOffersMapping"] = [OrderedDict([("Id", fm3track.mapping_id(cfg["offer"])), ("OfferId", offer),
                                                ("ContentId", eid), ("ContentType", 3)])]
    log(rep, f"ContentOffers {offer:016X} (offering {cfg['offer']}, license mask 0, hidden) -> environment {eid}")
    # layouts
    tcols = [r[1] for r in f4.execute("PRAGMA table_info(Tracks)")]
    tdonor = rows(f4, "SELECT * FROM Tracks WHERE id=?", (cfg["donor_track"],))[0]
    out["Tracks"] = []
    for tid, (rib, base, rev) in cfg["tracks"].items():
        if f4.execute("SELECT 1 FROM Tracks WHERE id=?", (tid,)).fetchone():
            raise SystemExit(f"FM4 already has Tracks row {tid}")
        r3 = rows(f3, "SELECT * FROM Tracks WHERE id=?", (tid,))[0]
        row = OrderedDict()
        for c in tcols:
            if c in r3:
                row[c] = r3[c]
                same = f4.execute(f"SELECT COUNT(DISTINCT [{c}]), MIN([{c}]) FROM Tracks").fetchone()
                if same[0] == 1 and r3[c] != same[1]:
                    row[c] = same[1]           # XMirror321: 0 on every FM4 track (fm3track.convert_rows)
                    log(rep, f"  Tracks {tid}.{c}: FM3's {r3[c]!r} -> {same[1]!r}, the value of every FM4 track")
            else:
                row[c] = tdonor[c]
        row["IsReverse"] = 1 if rev else 0
        row["IsHomespace"] = 0
        row["CarsPerUniverse"] = 0
        row["IsRealWorld"] = 0
        row["SatImageName"] = str(tid)
        row["RichPresence"] = tdonor["RichPresence"]
        if src_env(cfg) != cfg["env"]:                  # FM3's layout in a new environment of its own
            row["MediaName"], row["EnvironmentId"] = cfg["env"], cfg["env_id"]
        if cfg.get("env_row_from") is not None:          # FM3's environment under a new id
            row["EnvironmentId"] = cfg["env_id"]
        if cfg.get("fm3_thumb"):                         # the art under this environment's own thumb name
            t = cfg["thumb"]
            row["Logo"] = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos\\L_TRK_{t}.tga"
            row["LogoSmall"] = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos_SM\\L_TRK_{t}.tga"
            row["MiniRibbonPath"] = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Mini_Track_Ribbons\\RIB_{t}{rib + 1}.tga"
        for c, want in (("RibbonIndex", rib), ("ReverseIndex", base), ("MediaName", cfg["env"]), ("EnvironmentId", cfg["env_id"])):
            if row[c] != want:
                raise SystemExit(f"Tracks {tid}: registry and FM3 row disagree on {c}: {row[c]!r} / {want!r}")
        out["Tracks"].append(row)
    borrowed.append(f"Tracks.RichPresence / QuickRaceLapCountKinect from FM4 track {cfg['donor_track']} (FM3's "
                    f"presence values index FM3's own strings)")
    log(rep, f"Tracks {', '.join(str(t) for t in cfg['tracks'])}: FM3's rows, FM4's columns")
    return aux_rows(cfg, out, f3, f4, rep)


def host_rows(cfg, f3, f4, rep, borrowed):
    """The database rows of a layout hosted in an FM4 environment (cfg["host_env"]): FM3's Tracks row in that
    environment, its MediaName this pack's folder (the loader's paths: render archive, ribbons, AI, settings), the
    UI columns of cfg["host_track_cols"]; no Environments row or offer (the host's)."""
    out = OrderedDict()
    tcols = [r[1] for r in f4.execute("PRAGMA table_info(Tracks)")]
    tdonor = rows(f4, "SELECT * FROM Tracks WHERE id=?", (cfg["donor_track"],))[0]
    out["Tracks"] = []
    for tid, (rib, base, rev) in cfg["tracks"].items():
        if f4.execute("SELECT 1 FROM Tracks WHERE id=?", (tid,)).fetchone():
            raise SystemExit(f"FM4 already has Tracks row {tid}")
        r3 = rows(f3, "SELECT * FROM Tracks WHERE id=?", (tid,))[0]
        row = OrderedDict()
        for c in tcols:
            if c in r3:
                row[c] = r3[c]
                same = f4.execute(f"SELECT COUNT(DISTINCT [{c}]), MIN([{c}]) FROM Tracks").fetchone()
                if same[0] == 1 and r3[c] != same[1]:
                    row[c] = same[1]
                    log(rep, f"  Tracks {tid}.{c}: FM3's {r3[c]!r} -> {same[1]!r}, the value of every FM4 track")
            else:
                row[c] = tdonor[c]
        row["IsReverse"] = 1 if rev else 0
        row["IsHomespace"] = 0
        row["CarsPerUniverse"] = 0
        row["RichPresence"] = tdonor["RichPresence"]
        row.update(cfg.get("host_track_cols", {}))
        row["MediaName"], row["EnvironmentId"] = cfg["env"], cfg["host_env"]
        row["RibbonIndex"], row["ReverseIndex"] = rib, base
        out["Tracks"].append(row)
    borrowed.append(f"Tracks.RichPresence / QuickRaceLapCountKinect / SatImageName from FM4 track {cfg['donor_track']}")
    log(rep, f"Tracks {', '.join(str(t) for t in cfg['tracks'])}: FM3's rows in FM4 environment {cfg['host_env']}, "
             f"MediaName '{cfg['env']}' (this pack's folder); no Environments row or offer")
    return aux_rows(cfg, out, f3, f4, rep)


def aux_rows(cfg, out, f3, f4, rep):
    """The grids, splits and turn sections FM4 lacks for out["Tracks"]."""
    fm3_ai = ci(cfg["fm3"], "AI", "Tracks")
    grids, splits, turns = [], [], []
    done_grids = set()
    new_grid = {}
    for row in out["Tracks"]:
        tid = row["id"]
        rib, base, rev = cfg["tracks"][tid]
        ai = fm3track.ai_name(src_env(cfg), rib, rev)
        geo = read_mlp(ci(fm3_ai, ai + ".geo").read_bytes())
        g = row["DefaultStartGridPositionsId"]
        n4 = f4.execute("SELECT COUNT(*) FROM StartGridPositions WHERE id=?", (g,)).fetchone()[0]
        if 0 < n4 < 16 and g not in new_grid:
            # FM4's disc has a stray part-grid under FM3's id (128: one row; the game's own extrapolation of the
            # missing slots reads rows that do not exist, so a 12-car race stacked 11 cars): FM3's grid
            # under a new id of the pack's block (the game reads the id as a 32-bit int into
            # "... WHERE id=%d", sub_82488220)
            new_grid[g] = fm3track.pack_row_id(cfg["offer"], len(new_grid) + 1)
            log(rep, f"  StartGridPositions {g}: FM4's disc has {n4} row(s) under that id; FM3's grid as {new_grid[g]}")
        gid = new_grid.get(g, g)
        row["DefaultStartGridPositionsId"] = gid
        if gid not in done_grids and not f4.execute("SELECT 1 FROM StartGridPositions WHERE id=?", (gid,)).fetchone():
            r3 = rows(f3, "SELECT * FROM StartGridPositions WHERE id=?", (g,))[0]
            gr, fixed = grid_rows(r3, geo, row["StartLine"], gid)
            grids += gr
            done_grids.add(gid)
            if fixed:
                log(rep, f"  StartGridPositions {gid} (track {tid}, StartLine {row['StartLine']}): slots "
                         f"{[k + 1 for k in fixed]} measured from the start line on the pass the car faces along")
        if not f4.execute("SELECT 1 FROM SplitPoints WHERE TrackId=?", (tid,)).fetchone():
            # FM3's rows in FM3's order, under the track's own id block (FM4 disc's MAX(ID) + 1 gave two ports
            # and the Launch Track Pack the same ids, and the later pack's rows replaced the earlier's)
            for k, r in enumerate(rows(f3, "SELECT * FROM SplitPoints WHERE TrackId=?", (tid,)), 1):
                splits.append(OrderedDict([("ID", fm3track.track_row_id(tid, k)), ("TrackId", tid), ("Split", r["Split"])]))
        if not f4.execute("SELECT 1 FROM TurnSections WHERE TrackId=?", (tid,)).fetchone():
            turns += turn_rows(read_mlp(ci(fm3_ai, ai + ".seg").read_bytes()), tid)
        for t, key in (("GraffitiPoints", "TrackId"), ("TrackStartingMerges", "Tracks_id"),
                       ("TrackPittingZones", "Tracks_id"), ("FlyingStartPositions", "id")):
            if not f4.execute(f"SELECT 1 FROM [{t}] WHERE [{key}]=?", (tid,)).fetchone():
                r3s = rows(f3, f"SELECT * FROM [{t}] WHERE [{key}]=?", (tid,))
                if not r3s:
                    log(rep, f"  {t} {tid}: none in FM3 either")
                    continue
                # FM3's rows, FM4's columns (GraffitiPoints gains an ID)
                c4 = [r[1] for r in f4.execute(f"PRAGMA table_info([{t}])")]
                rows_out = out.setdefault(t, [])
                for r in r3s:
                    row = OrderedDict((col, r.get(col)) for col in c4)
                    if "ID" in c4 and "ID" not in r:
                        row["ID"] = fm3track.pack_row_id(cfg["offer"], len(rows_out) + 1)   # the pack's block
                    rows_out.append(row)
                log(rep, f"  {t} {tid}: {len(r3s)} rows from FM3")
    out["StartGridPositions"] = grids
    out["SplitPoints"] = splits
    out["TurnSections"] = turns
    log(rep, f"  StartGridPositions: grids {sorted(done_grids)} projected onto the AI line ({len(grids)} slots); "
             f"SplitPoints {len(splits)} from FM3; TurnSections {len(turns)} from the AI .seg corners; FM4 still has "
             f"the drift zones, start merges, pit zones and flying starts")
    return out


# -- environment files ------------------------------------------------------------------------------------
# TrackSettings values FM3's own effects read (sun and shadow direction, the baked lightmaps' sun; ambient,
# shadow, light and dark colours, lightmap levels, road specular, sky scale: in a frame capture V2LightmapColor1/2 =
# DarkColor / LightColor, shad_color = ShadowColor, RoadSpecularParams2 = RoadSpecular's):
# FM3's, attribute by attribute where FM4's element has the attribute. FM4's own (tone map, exposure, bloom,
# image-based lighting, LightAmbient and the SH lighting, which only FM4's car and crowd shaders read, and the fog)
# stay the donor's.
# Exposure (A/B on a fixed view at New York's start): FM3's bloom (scale 1.6, cutoff
# 1.4: FM4's 4.0 / 1.3 haloed every sign and window); the donor's skyScale (FM3's 1.4 blew the sky out under FM4's
# tone map) and RoadSpecular (FM3's glossiness 7 / 3 is a broad lobe that turned the sunlit road white).
FM3_SETTINGS = ("ShadowLightDirection", "SunDirection", "LightDirection", "SkyboxHeightOffset", "ShadowColor",
                "LightColor", "DarkColor", "GlobalSpecularLevel", "TrackLightMapParams", "bloomScale",
                "bloomCutoff")


def track_settings(cfg, rep, borrowed):
    """FM4's donor TrackSettings (Version 58: FM4's tone map and exposure) with FM3's values for what FM3's effects
    read (FM3_SETTINGS and the fog)."""
    import xml.etree.ElementTree as ET
    d = ci(fm3track.FM4_MEDIA, "tracks", cfg["settings_donor"], "TrackSettings.xml").read_text(encoding="latin-1")
    t3 = ci(cfg["fm3"], "Tracks", src_env(cfg), "TrackSettings.xml").read_text(encoding="latin-1")
    s3 = ET.fromstring(t3)
    keep = []
    for tag in cfg.get("fm3_settings", FM3_SETTINGS):
        e3 = s3.find(tag)
        if e3 is None:
            continue
        pat = re.compile(rf"<{tag}\b([^>]*)/>")
        m = pat.search(d)
        if not m:
            continue
        attrs4 = re.findall(r'(\w+)="([^"]*)"', m.group(1))
        attrs = "".join(f' {k}="{e3.attrib.get(k, v)}"' for k, v in attrs4)
        d = d[:m.start()] + f"<{tag}{attrs}/>" + d[m.end():]
        keep.append(tag)
    over = dict(cfg.get("settings_override", {}))
    over.update(json.loads(os.environ.get("FM3_TS_TEST", "{}")))          # test runs only
    for tag, vals in over.items():
        m = re.search(rf"<{tag}\b([^>]*)/>", d)
        if m:
            attrs = "".join(f' {k}="{vals.get(k, v)}"' for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1)))
            d = d[:m.start()] + f"<{tag}{attrs}/>" + d[m.end():]
            keep.append(f"{tag} {vals} (ours)")
    m3, m4 = re.search(r"<Fog>.*?</Fog>", t3, re.S), re.search(r"<Fog>.*?</Fog>", d, re.S)
    # FM3's fog (near 0, 40% at 770 m) through FM4's crowd shaders turns the far crowd white: the donor's fog
    # unless an environment asks for FM3's (test, ny50 / ny51)
    if m3 and m4 and cfg.get("fm3_fog", False):
        d = d[:m4.start()] + m3.group() + d[m4.end():]
        keep.append("Fog")
    if cfg.get("fog_override"):
        # the fog's first layer (Settings0) for FM3's effects (fog_clamp_near): Near is their clamp, Far sets their
        # slope (FarDensity - NearDensity) / (Far - Near), Color is lerped to before FM4's tone map squares the
        # scene (so the square root of FM4's colour); FarDensity, FM4's own density, stays
        s0 = re.search(r"<Settings0>.*?</Settings0>", d, re.S)
        blk = s0.group()
        for tag, vals in cfg["fog_override"].items():
            m = re.search(rf"<{tag}\b([^>]*)/>", blk)
            attrs = "".join(f' {k}="{vals.get(k, v)}"' for k, v in re.findall(r'(\w+)="([^"]*)"', m.group(1)))
            blk = blk[:m.start()] + f"<{tag}{attrs}/>" + blk[m.end():]
        d = d[:s0.start()] + blk + d[s0.end():]
        keep.append(f"Fog Settings0 {cfg['fog_override']} (ours)")
    borrowed.append(f"TrackSettings.xml = FM4 {cfg['settings_donor']}'s (Version 58) with FM3's {', '.join(keep)}")
    log(rep, f"TrackSettings.xml BORROWED: FM4 {cfg['settings_donor']}'s, FM3's {', '.join(keep)} kept")
    return d.encode("latin-1")


def probes(cfg, rib, rep, borrowed):
    """Lighting probes for base ribbon `rib` (FM3 has none): the donor environment's median probe, at every 4th
    waypoint of the ribbon's AI line, the donor's lateral spread of probes."""
    env4 = ci(fm3track.FM4_MEDIA, "tracks", cfg["settings_donor"])
    donor = next(p for p in sorted(env4.iterdir()) if p.name.lower().endswith(".sh"))
    recs = fm3track.read_sh(donor.read_bytes())
    allp = np.array([p for _wp, ps in recs for p in ps])
    med = np.median(allp[:, 1:], axis=0)
    chis = sorted({round(p[0], 3) for _wp, ps in recs[:50] for p in ps})
    lat = [chis[0], chis[len(chis) // 2], chis[-1]] if len(chis) >= 3 else chis
    geo = read_mlp(ci(cfg["fm3"], "AI", "Tracks", fm3track.ai_name(src_env(cfg), rib, False) + ".geo").read_bytes())
    n = len(geo["fWaypointX"])
    out = [(wp, [tuple([c] + list(map(float, med))) for c in lat]) for wp in range(0, n, 4)]
    borrowed.append(f"lighting probes {cfg['env']}_ribbon{rib:02d}.sh: FM4 {donor.name}'s median probe everywhere")
    log(rep, f"  {cfg['env']}_ribbon{rib:02d}.sh BORROWED: {len(out)} records, the median of FM4 {donor.name}")
    return fm3track.write_sh(out)


# FM4's UI art per environment / layout: (folder, name pattern, FM4 template for size and format, FM3 source or
# None) [V: FM4 Le Mans' files]. {t} = the FM4 thumb name, {f} = FM3's, {n} = ribbon + 1.
UI_SLOTS = [
    ("UI4/Logos/Mini_Track_Ribbons", "RIB_{t}{n}", "RIB_LeMans1", "UI4/Logos/Mini_Track_Ribbons/RIB_{f}{n}"),
    ("UI4/Logos/Track_Ribbons_LG", "RIB_{t}{n}", "RIB_LeMans1", "UI4/Logos/Mini_Track_Ribbons/RIB_{f}{n}"),
    ("UI4/Logos/Track_Ribbons_Kinect", "RIB_{t}{n}", "RIB_LeMans1", "UI4/Logos/Mini_Track_Ribbons/RIB_{f}{n}"),
    ("UI4/World_Tour/SAT_RIBBONS", "RIB_{t}{n}", "RIB_LeMans2", "UI4/Logos/Mini_Track_Ribbons/RIB_{f}{n}"),
    ("UI4/Logos/Track_Logos", "L_TRK_{t}", "L_TRK_LeMans", "UI4/Logos/Track_Logos/L_TRK_{f}"),
    ("UI4/Logos/Track_Logos_SM", "L_TRK_{t}", "L_TRK_LeMans", "UI4/Logos/Track_Logos_SM/L_TRK_{f}"),
    ("UI4/Logos/Track_Logos_Kinect", "L_TRK_{t}", "L_TRK_LeMans", "UI4/Logos/Track_Logos/L_TRK_{f}"),
    ("UI4/Track_Images", "{t}1", "LeMans1", "UI4/Track_Images/{f}1"),
]


def fm3_ui():
    """{lower-case path: info} of FM3 disc 1's Media\\UI\\Textures.zip, and the zip (it holds the DLC tracks' logos and
    ribbons too: Sidewinder's L_TRK_TestTrackInfield, RIB_TestTrackInfield1-18, TestTrackInfield1-3)."""
    z = FZip(ci(fm3track.FM3_DISC, "UI", "Textures.zip"))
    return z, {i.filename.lower(): i for i in z.infos()}


def _key_white(img):
    """FM3's UI art is drawn on opaque white; FM4's has alpha: white keyed out (soft edge)."""
    a = np.asarray(img.convert("RGBA"), dtype=np.float64).copy()
    lum = a[:, :, :3].min(axis=2)
    a[:, :, 3] = np.clip((255.0 - lum) * 4.0, 0, 255) * (a[:, :, 3] / 255.0)
    from PIL import Image
    return Image.fromarray(a.astype(np.uint8), "RGBA")


def _fit(img, w, h, cover=False, margin=0.0):
    """img scaled to fit (or, cover=True, to fill and crop) a w x h canvas, centred, transparent around.
    Resized premultiplied and pasted without a mask: a straight-alpha resize pulls the transparent
    pixels' colour into the edge, and pasting with itself as the mask squared the alpha."""
    from PIL import Image
    iw, ih = img.size
    s = (max if cover else min)(w * (1 - margin) / iw, h * (1 - margin) / ih)
    im = img.convert("RGBA").convert("RGBa").resize((max(1, round(iw * s)), max(1, round(ih * s))),
                                                     Image.LANCZOS).convert("RGBA")
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.paste(im, ((w - im.size[0]) // 2, (h - im.size[1]) // 2))
    return out


def _encode_xds(template, img):
    """The FM4 template .xds with its base level replaced by img (its size): uncompressed formats through
    xds.encode_rgba, DXT1 / DXT5 through homespace_floor's block encoder."""
    import xds as xdsmod
    x = xdsmod.Xds(template)
    f = x.fetch
    img = img.convert("RGBA")
    if img.size != (f.width, f.height):
        img = img.resize((f.width, f.height))
    if x.fmt[4] in xdsmod.ENCODABLE:
        return x.encode_rgba(f.width, f.height, img.tobytes())
    hf = _homespace_floor()
    fmt = {"DXT1": 18, "DXT4_5": 20}[next(k for k in ("DXT1", "DXT4_5") if k in x.format_name)]
    a = np.asarray(img, dtype=np.float64)
    ph, pw = (-a.shape[0]) % 4, (-a.shape[1]) % 4
    if ph or pw:
        a = np.pad(a, ((0, ph), (0, pw), (0, 0)), mode="edge")
    return x._with_linear_blocks(bytearray(hf.encode_level(fmt, a)))


def _replacement(rep_dir, folder, name):
    """The player's PNG for one UI slot: replacements\\ui\\<folder>\\<name>.png or <folder's last part>__<name>.png
    (the `art` export's naming), any case."""
    d = rep_dir / Path(folder)
    if not d.is_dir():
        return None
    want = {f"{name}.png".lower(), f"{folder.split('/')[-1]}__{name}.png".lower()}
    return next((p for p in sorted(d.iterdir()) if p.name.lower() in want), None)


# slots that share a picture at different sizes: a slot without its own PNG takes the largest sibling's, scaled
UI_FAMILIES = [("UI4/Logos/Track_Logos", "UI4/Logos/Track_Logos_SM", "UI4/Logos/Track_Logos_Kinect"),
               ("UI4/Logos/Track_Ribbons_LG", "UI4/World_Tour/SAT_RIBBONS", "UI4/Logos/Track_Ribbons_Kinect",
                "UI4/Logos/Mini_Track_Ribbons")]


def _family_replacement(rep_dir, folder, name):
    from PIL import Image
    for fam in UI_FAMILIES:
        if folder in fam:
            found = [p for p in (_replacement(rep_dir, f2, name) for f2 in fam if f2 != folder) if p]
            return max(found, key=lambda p: Image.open(p).size[0], default=None)
    return None


def ui_art(cfg, main, rep, borrowed):
    """UI art, named as the game computes the names (19.6): per slot the player's PNG in
    data\\art\\fm3tracks\\<env>\\replacements\\ui\\<folder>\\<name>.png, else a placeholder made from FM3's own art
    (white keyed out, fitted to FM4's size and format; the track picture from originals\\vista.png when present),
    else FM4's generic art (BORROWED)."""
    from PIL import Image
    import io
    import xds as xdsmod
    tz, tidx = fm3track.tex_zip()
    z3, idx3 = fm3_ui()
    t4, t3 = cfg["thumb"], cfg.get("fm3_thumb", cfg["thumb"])
    rep_dir = art_dir(cfg) / "replacements" / "ui"
    st = Counter()
    for folder, pat, tmpl, src3 in UI_SLOTS:
        ribs = [None] if "{n}" not in pat else [r for r, *_ in cfg["tracks"].values()]
        for rib in ribs:
            n = (rib or 0) + 1 if rib is not None else 1
            name = pat.format(t=t4, n=n)
            dst = f"{folder}/{name}.xds"
            # an environment may take another FM4 file as the slot's size / format (ui_templates: Track_Logos_SM is
            # 132x80 on 30 of FM4's 34 tracks, Le Mans' 132x68)
            tmpl = cfg.get("ui_templates", {}).get(folder, tmpl)
            template = tz.read(tidx[f"{folder}/{tmpl}.xds".lower()])
            f = xdsmod.Xds(template).fetch
            png = _replacement(rep_dir, folder, name)
            fam = None if png else _family_replacement(rep_dir, folder, name)
            if png:
                img, how = Image.open(png).convert("RGBA"), "replacement"
                if img.size != (f.width, f.height):
                    img = _fit(img, f.width, f.height)
            elif fam:
                img, how = _fit(Image.open(fam).convert("RGBA"), f.width, f.height), "scaled from a replacement"
            elif cfg.get("fm4_logo") and "Track_Logos" in folder and f"{folder}/{cfg['fm4_logo']}.xds".lower() in tidx:
                # FM4's own logo of this name (the rally's "RALLY di POSITANO", which FM4 gave its circuit)
                main[f"media/UI/Textures/{dst}"] = tz.read(tidx[f"{folder}/{cfg['fm4_logo']}.xds".lower()])
                st["FM4's own logo"] += 1
                continue
            elif folder.endswith("Track_Images") and (art_dir(cfg) / "originals" / "vista.png").is_file():
                img = _fit(Image.open(art_dir(cfg) / "originals" / "vista.png").convert("RGBA"), f.width, f.height, cover=True)
                how = "vista capture"
            else:
                f3 = cfg.get("fm3_rib_thumb", t3) if "RIB_" in src3 else t3
                k = src3.format(f=f3, n=cfg.get("fm3_ribbon_art", {}).get(rib, n) if rib is not None else n).lower() + ".xds"
                if k not in idx3:
                    st["no FM3 art: FM4's generic"] += 1
                    log(rep, f"  art {dst}: FM3 has no {k}")
                    continue
                w3, h3, rgba = xdsmod.Xds(z3.read(idx3[k])).decode_rgba()
                im3 = Image.frombytes("RGBA", (w3, h3), bytes(rgba))
                if folder.endswith("Track_Images"):
                    img = _fit(im3, f.width, f.height, cover=True)
                else:
                    img = _fit(_key_white(im3), f.width, f.height, margin=0.08)
                how = "FM3's art (placeholder)"
            main[f"media/UI/Textures/{dst}"] = _encode_xds(template, img)
            st[how] += 1
    log(rep, f"UI art: {dict(st)}")
    if cfg.get("fm4_relogo"):
        # the other environment's logo: FM4's own sizes, but the Kinect one (the rally's art) from the large one
        logo = cfg["fm4_relogo"]["logo"]
        w, h, rgba = xdsmod.Xds(tz.read(tidx[f"UI4/Logos/Track_Logos/{logo}.xds".lower()])).decode_rgba()
        large = Image.frombytes("RGBA", (w, h), bytes(rgba))
        for folder in ("UI4/Logos/Track_Logos", "UI4/Logos/Track_Logos_SM", "UI4/Logos/Track_Logos_Kinect"):
            template = tz.read(tidx[f"{folder}/{logo}.xds".lower()])
            f = xdsmod.Xds(template).fetch
            png = _replacement(rep_dir, folder, logo) or _family_replacement(rep_dir, folder, logo)
            if png:
                img, how = _fit(Image.open(png).convert("RGBA"), f.width, f.height), "the player's"
            elif folder.endswith("Kinect"):
                img, how = _fit(large.convert("RGBA"), f.width, f.height), f"FM4's Track_Logos/{logo} scaled"
            else:
                log(rep, f"  art {folder}/{logo}: FM4's own")
                continue
            main[f"media/UI/Textures/{folder}/{logo}.xds"] = _encode_xds(template, img)
            log(rep, f"  art {folder}/{logo}: {how}")
    nph = st.get("FM3's art (placeholder)", 0)
    if nph:
        borrowed.append(f"UI art: {nph} placeholders made from FM3's own art (the player's "
                        f"repaints in replacements\\ui replace them)")


def segcams_merge(cfg, rib, rev, fm3_text, rep, borrowed, near=8.0, min_run=150.0):
    """Replay cameras (TrackSegCams.xml, cuts keyed to the lap fraction): where this layout's AI line runs on the
    road of an FM4 layout of the same place (`segcams_donor`, forward or reverse: within `near` m and heading the
    same way for at least `min_run` m), that layout's own cuts, their lap fractions mapped onto this line; FM3's
    elsewhere, the FM3 cut in force at the end of each such stretch taken up again there."""
    import xml.etree.ElementTree as ET
    from fm4track import geo_points
    env4, drib = cfg["segcams_donor"]["reverse" if rev else "forward"]
    dname = fm3track.ai_name(env4, drib, rev)
    dpts = np.array(geo_points(ci(fm3track.FM4_MEDIA, "AI", "Tracks", dname + ".geo")))[:, :2]
    npts = np.array(geo_points(ci(cfg["fm3"], "AI", "Tracks", fm3track.ai_name(src_env(cfg), rib, rev) + ".geo")))[:, :2]

    def fractions(p):
        s = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))])
        return s / s[-1], s[-1]

    def tangents(p):
        t = np.roll(p, -2, axis=0) - p
        return t / np.maximum(np.linalg.norm(t, axis=1), 1e-9)[:, None]
    fn, ln = fractions(npts)
    fd, _ = fractions(dpts)
    tn, td = tangents(npts), tangents(dpts)
    # for every waypoint of this line: the nearest donor waypoint, if on the same road the same way
    d2 = ((npts[:, None, :] - dpts[None, :, :]) ** 2).sum(2) if len(npts) * len(dpts) < 3e7 else None
    if d2 is None:
        j = np.array([int(((dpts - q) ** 2).sum(1).argmin()) for q in npts])
    else:
        j = d2.argmin(1)
    ok = (np.linalg.norm(npts - dpts[j], axis=1) < near) & ((tn * td[j]).sum(1) > 0.9)
    runs, i = [], 0
    while i < len(npts):
        if not ok[i]:
            i += 1
            continue
        k = i
        while k + 1 < len(npts) and ok[k + 1] and 0 <= fd[j[k + 1]] - fd[j[k]] < 0.02:
            k += 1
        if (fn[k] - fn[i]) * ln >= min_run:
            runs.append((i, k))
        i = k + 1
    r3 = ET.fromstring(fm3_text)
    r4 = ET.fromstring(fm3track.convert_cams(ci(fm3track.FM4_MEDIA, "tracks", env4, f"Ribbon_{drib:02d}",
                                                   "TrackSegCams.xml").read_text(encoding="latin-1")))
    c3 = [c for c in r3 if c.tag == "Cam"]
    c4 = [c for c in r4 if c.tag == "Cam"]
    at3 = [float(c.get("StartCut")) for c in c3]
    at4 = [float(c.get("StartCut")) for c in c4]
    import copy
    keep = list(c3)
    added = 0
    for i, k in runs:
        a, b = fn[i], fn[k]
        g = fd[j[i:k + 1]]
        f = fn[i:k + 1]

        def active(starts, x):
            m = [n for n, s in enumerate(starts) if s <= x]
            return m[-1] if m else len(starts) - 1
        keep = [c for c in keep if not (a <= float(c.get("StartCut")) < b)]
        new = []
        first = copy.deepcopy(c4[active(at4, g[0])])
        first.set("StartCut", f"{a:.6f}")
        new.append(first)
        for n, s in enumerate(at4):
            if g[0] < s < g[-1]:
                c = copy.deepcopy(c4[n])
                c.set("StartCut", f"{float(np.interp(s, g, f)):.6f}")
                new.append(c)
        back = copy.deepcopy(c3[active(at3, b)])
        back.set("StartCut", f"{b:.6f}")
        new.append(back)
        keep += new
        added += len(new) - 1
    keep.sort(key=lambda c: float(c.get("StartCut")))
    out = ET.Element("Cams", OrderedDict(r3.attrib))
    for c in keep:
        out.append(c)
    out.set("NumCams", str(len(keep)))
    lines = [""]
    fm3track.xml_out(out, 0, "\r\n", lines)
    span = sum((fn[k] - fn[i]) * ln for i, k in runs)
    log(rep, f"  replay cameras ribbon {rib}: FM4 {dname}'s on {len(runs)} stretch(es), {span:.0f} m of {ln:.0f} m "
             f"({added} of its cuts), FM3's elsewhere")
    if runs and rib == min(cfg["tracks"].values())[0]:
        borrowed.append(f"replay cameras on the stretches shared with FM4 {env4}: FM4's own")
    return "\r\n".join(lines) + "\r\n"


def prerace_pick(fm3_text, pts, min_fov=30.0, min_height=6.0):
    """[index] of FM3's first wide scenic cut: a world-space camera with FOV at least `min_fov` and its eye at
    least `min_height` m above the nearest AI waypoint (FM3's files open with car close-ups and
    telephotos too, a telephoto onto a grandstand side showed low-detail cars). Else the first cut."""
    cams = re.findall(r"<Cam .*?</Cam>|<Cam [^>]*/>", fm3_text, re.S)
    for i, cam in enumerate(cams[:-1]):
        k = re.search(r'<Key Time="[^"]+" PosX="([^"]+)" PosY="([^"]+)" PosZ="([^"]+)" [^>]*FOV="([^"]+)"', cam)
        if not k or 'PosAnimType="WorldSpace"' not in cam:
            continue
        x, y, z, fov = (float(v) for v in k.groups())
        near = min(pts, key=lambda p: (p[0] - x) ** 2 + (p[1] - z) ** 2)
        if fov >= min_fov and y - near[2] >= min_height:
            return [i]
    return [0]


def prerace(cfg, rib, rev, fm3_text, rep, borrowed, start_fraction=None):
    """Pre-race cuts in FM4's rhythm (the camera rule): FM3's wide vista(s) `prerace.vistas`, then the
    car cuts of FM4 `prerace.donor`'s PreRaceCams.xml (fm3track.prerace_fm4_rhythm) with their car markers moved
    onto this layout's AI line `prerace.at` metres from its start: each marker keeps its yaw
    relative to the donor's AI line there (CarYaw - heading clusters at +-90 degrees over FM4's 228 files:
    the same convention), its side offset from the line (at most 3 m) and its height above it. The cuts
    themselves are car-space, so they frame the car wherever it stands."""
    pr = cfg["prerace"]
    env4, drib = pr["donor"]
    donor = ci(fm3track.FM4_MEDIA, "tracks", env4, f"Ribbon_{drib:02d}", "PreRaceCams.xml").read_text(encoding="latin-1")
    from fm4track import geo_points
    dpts = geo_points(ci(fm3track.FM4_MEDIA, "AI", "Tracks", f"{env4}_{drib:02d}.geo"))
    npts = geo_points(ci(cfg["fm3"], "AI", "Tracks", fm3track.ai_name(src_env(cfg), rib, rev) + ".geo"))
    vistas = prerace_pick(fm3_text, npts) if pr["vistas"] == "auto" else pr["vistas"]
    # a vista shown as a stretch of its own path (registry `prerace_window` {ribbon: {FM3 cut: (t0, t1, seconds)}})
    windows = cfg.get("prerace_window", {}).get(rib)
    if windows and not set(windows) <= set(vistas):
        raise SystemExit(f"prerace_window ribbon {rib}: cuts {sorted(windows)} are not the picked vistas {vistas}")
    out = fm3track.prerace_fm4_rhythm(fm3_text, donor, vistas, rep, windows=windows)

    def frame(pts, k):
        p, q = pts[k], pts[(k + 2) % len(pts)]
        h = math.atan2(q[0] - p[0], q[1] - p[1])
        return p, h, (math.cos(h), -math.sin(h))          # point, heading, unit right-ish normal in x / z

    acc = [0.0]
    for i in range(1, len(npts)):
        acc.append(acc[-1] + math.dist(npts[i - 1][:2], npts[i][:2]))
    at = pr["at"] + (start_fraction or 0.0) * acc[-1]       # a stage starts part-way round its ribbon
    kn = min(range(len(npts)), key=lambda i: abs(acc[i] - at))
    pn, hn, nn = frame(npts, kn)
    moved = 0

    def move(m):
        nonlocal moved
        x, y, z, w, yaw = (float(m.group(i)) for i in range(1, 6))
        kd = min(range(len(dpts)), key=lambda i: (dpts[i][0] - x) ** 2 + (dpts[i][1] - z) ** 2)
        pd, hd, nd = frame(dpts, kd)
        side = max(-3.0, min(3.0, (x - pd[0]) * nd[0] + (z - pd[1]) * nd[1]))
        ny_x, ny_z = pn[0] + side * nn[0], pn[1] + side * nn[1]
        ny_y = pn[2] + (y - pd[2])
        moved += 1
        return (f'CarPosition.x="{ny_x:.6f}" CarPosition.y="{ny_y:.6f}" CarPosition.z="{ny_z:.6f}" '
                f'CarPosition.w="{w:.6f}" CarYaw="{yaw - hd + hn:.6f}"')
    out = re.sub(r'CarPosition\.x="([^"]+)" CarPosition\.y="([^"]+)" CarPosition\.z="([^"]+)" '
                 r'CarPosition\.w="([^"]+)" CarYaw="([^"]+)"', move, out)
    log(rep, f"  pre-race ribbon {rib}: vista {vistas}, {moved} car markers moved to {at:.0f} m of {fm3track.ai_name(src_env(cfg), rib, rev)}")
    if rib == 0:
        borrowed.append(f"pre-race car cuts = FM4 {env4} ribbon {drib}'s PreRaceCams.xml (markers moved onto the "
                        f"layout's AI line)")
    return out


# -- build ------------------------------------------------------------------------------------------------
def model_boxes(cfg):
    """{render file number or 'sky': (min xyz, max xyz)} from the headers of FM3's render objects."""
    from fm4track import rmb_header
    z = FZip(ci(Path(cfg["fm3"]), "Tracks", src_env(cfg), "bin.zip"))
    out = {}
    for i in z.infos():
        parts = i.filename.lower().split(".")
        if len(parts) == 4 and parts[2] == "rmb" and parts[3] == "bin":
            _v, mn, mx, _n = rmb_header(z.read(i, check=False))
            out[int(parts[1]) if parts[1].isdigit() else parts[1]] = (mn, mx)
    return out


def pvs_model_count(d):
    """The number of model records of an FM3 .pvs (version 24), not counting the extra one after them."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    for _ in range(r.take("I")):
        r.vec("H"); r.vec("H"); r.vec("I"); r.vec("B")
    nt = r.take("I")
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    r.o += 56 * ni
    return r.take("I")


def pvs_bounds(d, boxes, rep):
    """FM3's .pvs (version 24) with every model record that has no bounds (identity, extents -1: 928 of New York's
    992) given its render object's box: identity rotation, the box centre as translation, the half extents
    [FM4's records all carry a box; FM4 reads version 24 itself, including the one extra
    instance and model a version < 26 file has after the models]. The extra model takes the sky's box."""
    d = bytearray(d)
    r = fm3track._Rd(bytes(d))
    r.take("III"); r.take("HH")
    for _ in range(r.take("I")):
        r.vec("H"); r.vec("H"); r.vec("I"); r.vec("B")
    nt = r.take("I")
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    r.o += 56 * ni
    n = 0

    def model(key):
        nonlocal n
        r.vec("I"); r.vec("I")
        at = r.o
        mat = r.take("16f")
        ext = r.take("4f")
        if tuple(round(v, 3) for v in ext) == (-1.0, -1.0, -1.0, 0.0) and key in boxes:
            mn, mx = boxes[key]
            c = [(a + b) / 2 for a, b in zip(mn, mx)]
            e = [(b - a) / 2 for a, b in zip(mn, mx)]
            struct.pack_into(">16f4f", d, at, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, c[0], c[1], c[2], 1,
                             e[0], e[1], e[2], 0)
            n += 1
    for m in range(r.take("I")):
        model(m)
    r.o += 56                                   # the extra instance (version < 26)
    model("sky")
    log(rep, f"  .pvs: {n} model records given their render object's box")
    return bytes(d)


def pvs_rename_stem(d, new):
    """FM3's .pvs (version 24) with its render-file stem string (after the environment instances) set to `new`."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    for _ in range(r.take("I")):
        r.vec("H"); r.vec("H"); r.vec("I"); r.vec("B")
    nt = r.take("I")
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    r.o += 56 * ni
    for _ in range(r.take("I")):
        r.vec("I"); r.vec("I"); r.take("16f"); r.take("4f")
    r.o += 56
    r.vec("I"); r.vec("I"); r.take("16f"); r.take("4f")
    ne = r.take("I")
    r.o += 56 * ne
    at = r.o
    old = r.string()
    nb = new.encode("latin-1")
    return d[:at] + struct.pack(">I", len(nb)) + nb + d[r.o:], old


def pvs_slot_kinds(d, mapping, rep):
    """FM3's .pvs (version 24) with texture-slot kinds (the record's last u32) remapped: FM4
    binds its own texture to a kind-20 slot (a 512 x 512 k_8_8 map, one such slot on every track), where FM3's road
    effects (road_diff_spec_ovly_blur_detailscale_2) expect FM3's DXT5 road detail: Amalfi's roads drew black."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    for _ in range(r.take("I")):
        r.vec("H"); r.vec("H"); r.vec("I"); r.vec("B")
    nt = r.take("I")
    out = bytearray(d)
    n = 0
    for q in range(nt):
        at = r.o + 28 * q + 24
        k = struct.unpack_from(">I", d, at)[0]
        if k in mapping:
            struct.pack_into(">I", out, at, mapping[k])
            n += 1
    log(rep, f"  .pvs: texture-slot kinds {mapping}: {n} slot(s)")
    return bytes(out)


LOOKAHEAD_MAX_MODELS, LOOKAHEAD_MAX_INSTANCES = 1000, 2000
FM4_MAX_INSTANCES = 2068                      # the most instances one section of FM4's own tracks lists (Nordschleife)


def pvs_lookahead(d, boxes, k, min_size, rep, sizes=None, cap_mb=None):
    """FM3's .pvs (version 24) with each section joined by the instances over `min_size` m (model box) that the `k`
    sections before and after it list, their models, and those of their textures the listing
    section streams. A section lists a far building or a tree group only 150-400 m before it (some
    trees only 50-120 m), and an object whose texture is not streamed draws its 32-pixel resident
    copy: pale far buildings that turn dark at a section boundary, alpha-tested tree cards that
    test away to nothing. The texture slots are what matters: instances and models alone changed
    nothing (scratch runs s1 / s3). Both directions: the reverse layouts use the same file. Added
    instances get the section's smallest weight; added slots keep the flag of the section they come
    from. With `sizes` ({texture id: streamed bytes}) and `cap_mb`, slots are added nearest section
    first while the section's streamed total stays within cap_mb (the streaming pool's headroom)."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    sec_at = r.o
    secs = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
    sec_end = r.o
    nt = r.take("I")
    slot_id = [struct.unpack_from(">I", d, r.o + 28 * q)[0] for q in range(nt)]
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    inst_model = [struct.unpack_from(">H", d, r.o + 56 * i)[0] for i in range(ni)]
    r.o += 56 * ni
    model_tex = []
    for _ in range(r.take("I")):
        model_tex.append(r.vec("I"))
        r.vec("I"); r.take("16f"); r.take("4f")
    r.o += 56
    r.vec("I"); r.vec("I"); r.take("16f"); r.take("4f")
    ne = r.take("I")
    r.o += 56 * ne
    r.string()
    r.o += 2
    for _ in range(r.take("I")):
        r.string()
    w_at = r.o
    weights = [r.vec("H") for _ in range(r.take("I"))]
    w_end = r.o

    def big(i):
        m = inst_model[i]
        if m not in boxes:
            return False
        mn, mx = boxes[m]
        return max(mx[q] - mn[q] for q in range(3)) > min_size
    n = len(secs)
    slot_flag = [dict(zip(s[2], s[3])) for s in secs]

    def size(t):
        return sizes.get(slot_id[t], 0) if (sizes and t < len(slot_id)) else 0
    cap = cap_mb * 2 ** 20 if (sizes and cap_mb) else None
    out_secs, out_w, mbs = [], [], []
    added = added_slots = 0

    def core(j):
        """Section j's (extra instances, added slots, their flags, streamed total): in C below when the track importers'
        C is on (xds.use_native), the same lists; this is its reference."""
        a, b, c, f = secs[j]
        have = set(a)
        extra = []
        c2, f2 = [], []
        cset = set(c)
        tot = sum(size(t) for t in c)
        models = set(b)
        for q in range(1, k + 1):
            for jj in ((j + q) % n, (j - q) % n):
                for i in secs[jj][0]:
                    if not big(i):
                        continue
                    if i not in have:
                        # FM4 draws none of the models listed past about 1,000 a section (its own
                        # largest: 1,031 models,068 instances): nearest sections first, within those
                        if inst_model[i] not in models and len(models) >= LOOKAHEAD_MAX_MODELS:
                            continue
                        if len(a) + len(extra) >= LOOKAHEAD_MAX_INSTANCES:
                            continue
                        have.add(i)
                        extra.append(i)
                        models.add(inst_model[i])
                    if inst_model[i] < len(model_tex):
                        for t in model_tex[inst_model[i]]:
                            if t not in cset and t in slot_flag[jj]:
                                if cap is not None and tot + size(t) > cap:
                                    continue
                                cset.add(t)
                                c2.append(t)
                                f2.append(slot_flag[jj][t])
                                tot += size(t)
        return extra, c2, f2, tot
    fast = None
    nat = getattr(sys.modules.get("xds"), "_NATIVE", None)
    if nat is not None:
        fast = nat.pvs_lookahead(secs, inst_model, [big(i) for i in range(len(inst_model))], model_tex,
                                 [size(t) for t in range(len(slot_id))], cap, k, LOOKAHEAD_MAX_MODELS, LOOKAHEAD_MAX_INSTANCES)
        if fast is not None and nat.CHECK:
            nat.check("pvs_lookahead", fast, [core(j) for j in range(n)])
    for j, (a, b, c, f) in enumerate(secs):
        extra, c_add, f_add, tot = fast[j] if fast is not None else core(j)
        c2, f2 = list(c) + c_add, list(f) + f_add
        mbs.append(tot / 2 ** 20)
        w = list(weights[j]) if j < len(weights) else [0] * len(a)
        lo = min(w) if w else 0
        a2 = list(a) + extra
        w2 = w + [lo] * len(extra)
        bset = set(b)
        b2 = list(b) + [m for m in dict.fromkeys(inst_model[i] for i in extra) if m not in bset]
        added += len(extra)
        added_slots += len(c2) - len(c)
        out_secs.append((a2, b2, c2, f2))
        out_w.append(w2)
    out = bytearray(d[:sec_at]) + struct.pack(">I", n)
    for a, b, c, f in out_secs:
        for fmt, v in (("H", a), ("H", b), ("I", c), ("B", f)):
            out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
    out += d[sec_end:w_at]
    out += struct.pack(">I", len(out_w))
    for w in out_w:
        out += struct.pack(f">I{len(w)}H", len(w), *w)
    out += d[w_end:]
    log(rep, f"  .pvs: look-ahead: instances over {min_size:g} m the {k} sections before / after list joined "
             f"({added} instances and {added_slots} streamed texture slots added; per section max "
             f"{max(len(x[0]) for x in out_secs)} instances, {max(len(x[1]) for x in out_secs)} models, "
             f"{max(len(x[2]) for x in out_secs)} slots (FM3's own: {max(len(s[0]) for s in secs)} / "
             f"{max(len(s[1]) for s in secs)} / {max(len(s[2]) for s in secs)})"
             + (f", streamed {max(mbs):.1f} MB, mean {sum(mbs) / n:.1f} MB, cap {cap_mb:g} MB)" if cap else ")"))
    return bytes(out)


def pvs_stream_listed(d, wanted, rep, sizes=None, sections=None):
    """FM3's .pvs (version 24) with every section that lists one of the models `wanted` ({model: name}) also
    streaming that model's texture slots (those some section streams, with the flag the most
    sections give them). A listed model whose textures the section does not stream draws its
    32-pixel resident copies; for New York's far buildings at the end of the start street
    those are pale, and the buildings turned dark where FM3's lists start streaming them.
    Outside the look-ahead's cap: a few buildings, at most 1.7 MB a section. `sections`
    (indices; None = every section) limits it to a stretch of the lap: Rally di Positano's
    town buildings are listed round most of the lap, but blur only where the road passes them."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    sec_at = r.o
    secs = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
    sec_end = r.o
    nt = r.take("I")
    slot_id = [struct.unpack_from(">I", d, r.o + 28 * q)[0] for q in range(nt)]
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    r.o += 56 * ni
    model_tex = []
    for _ in range(r.take("I")):
        model_tex.append(r.vec("I"))
        r.vec("I"); r.take("16f"); r.take("4f")
    flags = {}
    for a, b, c, f in secs:
        for t, fl in zip(c, f):
            flags.setdefault(t, Counter())[fl] += 1
    out = bytearray(d[:sec_at]) + struct.pack(">I", len(secs))
    added, grew, kb_max = 0, 0, 0.0
    only = None if sections is None else set(sections)
    for j, (a, b, c, f) in enumerate(secs):
        c2, f2 = list(c), list(f)
        have = set(c)
        for m in wanted if only is None or j in only else ():
            if m not in b or m >= len(model_tex):
                continue
            for t in model_tex[m]:
                if t in flags and t not in have:
                    have.add(t)
                    c2.append(t)
                    f2.append(flags[t].most_common(1)[0][0])
        if len(c2) > len(c):
            added += len(c2) - len(c)
            grew += 1
            kb_max = max(kb_max, sum((sizes or {}).get(slot_id[t], 0) for t in c2[len(c):]) / 1024)
        for fmt, v in (("H", a), ("H", b), ("I", c2), ("B", f2)):
            out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
    out += d[sec_end:]
    what = ", ".join(wanted.values()) if len(wanted) <= 8 else f"{len(wanted)} models"
    where = "" if only is None else f" in sections {min(only)}-{max(only)}"
    log(rep, f"  .pvs: the textures of {what} streamed where they are listed{where} ({added} slots "
             f"in {grew} sections, at most {kb_max:,.0f} KB a section)")
    return bytes(out)


def level_distances(levels, d, hold):
    """The three draw distances of a placed object with these levels (the flag bits present: 0x08 near, 0x10 middle,
    0x20 far; `d` its own), so that a level it lacks leaves no gap. The game's pick (sub_82888BB0): from the second
    distance on only the far level draws, at any distance; before the first only the near one; between them only the
    middle one. Without a far level the object's last one is held to `hold` m; without a middle one the near one is
    kept up to the second distance."""
    a, b, c = d
    if 0x20 in levels:
        return (a, b, c) if 0x10 in levels else (b, b, c)
    return (a, hold, hold) if 0x10 in levels else (hold, hold, hold)


SIGHT_REC = struct.Struct("<hhB30s")          # x, z in 0.1 m, the level's bit, a bit per section (240, the lowest first)


def sight_pack(rows):
    """{(x, z, level bit): sections} as the text of a "sight_lists" table."""
    return base64.b85encode(zlib.compress(b"".join(
        SIGHT_REC.pack(round(x * 10), round(z * 10), bit, sum(1 << j for j in js).to_bytes(30, "little"))
        for (x, z, bit), js in sorted(rows.items())), 9)).decode("ascii")


def sight_unpack(text):
    """A "sight_lists" table as {(x, z in 0.1 m, level bit): set of sections}."""
    out = {}
    for x, z, bit, m in SIGHT_REC.iter_unpack(zlib.decompress(base64.b85decode(text))):
        m = int.from_bytes(m, "little")
        out[x, z, bit] = {j for j in range(240) if m >> j & 1}
    return out


def pvs_level_lists(d, models, rep, sizes=None, far=None, sight=None):
    """FM3's .pvs (version 24) with (A) every section that lists one level of detail of a placed object of `models`
    ({render file: name}) also listing its other levels (the instances at the same position), their models and their
    models' streamed texture slots, and (B) with `far` ({"positions": [(x, z)], "reach": m, "bridge": sections}),
    those objects' far reach raised to `reach` and all their levels listed in every section that lists any of them
    (FM3's lists with the look-ahead) and in gaps of up to `bridge` sections between two such; these few entries may
    take a section up to 27 past LOOKAHEAD_MAX_INSTANCES (FM4's own files reach 2,068), and (C) with `sight`
    ({"hold": m, "table": sight_pack's text}) each level listed in the sections of the lap from which the object is in
    sight at that level's distances (up to FM4_MAX_INSTANCES), and the gaps its missing levels leave closed
    (level_distances).

    Why: a placed object's levels are separate instances at one position (the level in the flags' high
    byte, 0x08 near, 0x10 middle, 0x20 far) sharing three half-float distances at record bytes 20-25
    (Positano's palms: 700 / 800 / 900 m); the game picks the level by the car's distance and draws it
    only if the section lists that level. FM3's lists often name the near level where the middle or far
    one is due, so palms blink in and out (Rally di Positano's island, 7.9-8.15 km, GitHub issue 152),
    and often start or stop naming a palm in open view (three on the headland at 1.8 km). Added
    instances take the section's smallest weight; added slots the flag most sections give them. A
    section keeps to LOOKAHEAD_MAX_INSTANCES / _MODELS: past them the listed objects with the largest
    weight (the visibility render's pixel count) get their levels first, the rest are left as they were."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    sec_at = r.o
    secs = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
    sec_end = r.o
    nt = r.take("I")
    slot_id = [struct.unpack_from(">I", d, r.o + 28 * q)[0] for q in range(nt)]
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    inst_at = r.o
    recs = [d[inst_at + 56 * i:inst_at + 56 * (i + 1)] for i in range(ni)]
    r.o += 56 * ni
    model_tex = []
    for _ in range(r.take("I")):
        model_tex.append(r.vec("I"))
        r.vec("I"); r.take("16f"); r.take("4f")
    r.o += 56
    r.vec("I"); r.vec("I"); r.take("16f"); r.take("4f")
    ne = r.take("I")
    r.o += 56 * ne
    r.string()
    r.o += 2
    for _ in range(r.take("I")):
        r.string()
    w_at = r.o
    weights = [r.vec("H") for _ in range(r.take("I"))]
    w_end = r.o

    model = [struct.unpack_from(">H", x, 0)[0] for x in recs]
    lod = [(struct.unpack_from(">H", x, 4)[0] >> 8) & 0x38 for x in recs]
    pos = [struct.unpack_from(">3f", x, 26) for x in recs]
    group = {}
    for i in range(ni):
        if model[i] in models and lod[i] and pos[i] != (0.0, 0.0, 0.0):
            group.setdefault(tuple(round(v, 2) for v in pos[i]), []).append(i)
    of = {i: g for g in group.values() for i in g}
    flags = {}
    for _a, _b, c, f in secs:
        for t, fl in zip(c, f):
            flags.setdefault(t, Counter())[fl] += 1
    out_d = bytearray(d)
    # (B) the far objects: their instances, the far reach, and the sections that list them
    far_inst, far_secs, far_groups = [], set(), 0
    if far:
        for g in group.values():
            x, _y, z = pos[g[0]]
            if any(abs(x - px) < 0.2 and abs(z - pz) < 0.2 for px, pz in far["positions"]):
                far_inst += g
                far_groups += 1
        for i in far_inst:
            struct.pack_into(">e", out_d, inst_at + 56 * i + 24, far["reach"])
        fs = set(far_inst)
        on = sorted(j for j, s in enumerate(secs) if fs & set(s[0]))
        far_secs = set(on)
        # and the gaps of up to far["bridge"] sections between two that list them (the lap is closed): a listing that
        # stops and starts again 15 sections later is the island going out of view and back, or FM3's visibility
        # render missing a small far object; behind terrain the depth test hides it anyway
        for x, j0 in enumerate(on):
            k = (on[(x + 1) % len(on)] - j0) % len(secs)
            if 1 < k <= far.get("bridge", 0) + 1:
                far_secs.update((j0 + q) % len(secs) for q in range(1, k))
    # (C) the objects in sight: the sections of each level, and the distances without gaps
    seen, n_seen = {}, 0
    if sight:
        table = sight_unpack(sight["table"])
        for g in group.values():
            levels = {lod[i] for i in g}
            for i in g:
                own = struct.unpack_from(">3e", out_d, inst_at + 56 * i + 20)
                struct.pack_into(">3e", out_d, inst_at + 56 * i + 20, *level_distances(levels, own, sight["hold"]))
                js = table.get((round(pos[i][0] * 10), round(pos[i][2] * 10), lod[i]))
                n_seen += js is not None
                for j in js or ():
                    seen.setdefault(j, []).append(i)
        if n_seen < len(of):
            log(rep, f"  .pvs: {len(of) - n_seen} of {len(of)} placed objects' records are not in the sight table")
    out_secs, out_w = [], []
    added = added_far = added_seen = added_slots = capped = 0
    kb_max = 0.0
    for j, (a, b, c, f) in enumerate(secs):
        w = list(weights[j]) if j < len(weights) else [0] * len(a)
        wi = dict(zip(a, w))
        have, mset, cset = set(a), set(b), set(c)
        extra = []
        # (B) the far objects, every level (at most 27 entries, past the instance cap), then (C) the levels in sight (up
        # to FM4's own most), then (A) the other levels of each listed object, the most visible first
        want = [k for k in far_inst if k not in have] if j in far_secs else []
        nf = len(want)
        want += [k for k in seen.get(j, ()) if k not in have]
        ns = len(want)
        for i in sorted((i for i in a if i in of), key=lambda i: -wi.get(i, 0)):
            want += [k for k in of[i] if k not in have]
        for n, k in enumerate(want):
            if k in have:
                continue
            full = n >= nf and len(a) + len(extra) >= (FM4_MAX_INSTANCES if n < ns else LOOKAHEAD_MAX_INSTANCES)
            if full or (model[k] not in mset and len(mset) >= LOOKAHEAD_MAX_MODELS):
                capped += 1
                continue
            have.add(k)
            mset.add(model[k])
            extra.append(k)
            if n < nf:
                added_far += 1
            elif n < ns:
                added_seen += 1
            else:
                added += 1
        c2, f2 = list(c), list(f)
        for k in extra:
            for t in model_tex[model[k]] if model[k] < len(model_tex) else ():
                if t in flags and t not in cset:
                    cset.add(t)
                    c2.append(t)
                    f2.append(flags[t].most_common(1)[0][0])
        added_slots += len(c2) - len(c)
        kb_max = max(kb_max, sum((sizes or {}).get(slot_id[t], 0) for t in c2[len(c):]) / 1024)
        lo = min(w) if w else 0
        bset = set(b)
        new_models = [m for m in dict.fromkeys(model[k] for k in extra) if m not in bset]
        out_secs.append((list(a) + extra, list(b) + new_models, c2, f2))
        out_w.append(w + [lo] * len(extra))
    out = bytearray(d[:sec_at]) + struct.pack(">I", len(out_secs))
    for a, b, c, f in out_secs:
        for fmt, v in (("H", a), ("H", b), ("I", c), ("B", f)):
            out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
    out += out_d[sec_end:w_at] + struct.pack(">I", len(out_w))
    for w in out_w:
        out += struct.pack(f">I{len(w)}H", len(w), *w)
    out += d[w_end:]
    log(rep, f"  .pvs: every level listed with any level of {len(group)} placed objects ({len(models)} models): "
             f"{added} instances" + (f"; far reach of {far_groups} of them {far['reach']:g} m "
                                     f"({len(far_inst)} records), "
                                     f"every level in the {len(far_secs)} sections that list any: {added_far} instances"
                                     if far else "")
             + (f"; {added_seen} instances listed where they are in sight" if sight else "")
             + f"; {added_slots} streamed slots (at most {kb_max:,.0f} KB a section); {capped} left out at the "
             f"{LOOKAHEAD_MAX_INSTANCES:,} instance / {LOOKAHEAD_MAX_MODELS:,} model cap; per section max "
             f"{max(len(s[0]) for s in out_secs)} instances, {max(len(s[1]) for s in out_secs)} models")
    return bytes(out)


def pvs_stream_budget(d, budget, rep, always=(), sizes=None, budget_mb=None):
    """FM3's .pvs (version 24) with each section's list of textures to stream cut to `budget` slots [
    19.1]: FM4 streams every listed slot at full size into the physical heap, and New York's sections list 900-1,060
    (FM4's own: 170-475), so the heap ran out before the render objects' command buffers were allocated and nothing
    was drawn. Kept: the slots of the instances that cover most of the view (the section's weight per instance);
    the rest draw their resident copy, as FM4's own far objects do.
    With `sizes` ({texture id: streamed bytes}) and `budget_mb`, a section keeps slots in score order until their
    bytes reach budget_mb (the count `budget` is then only an upper bound). Score: the section's weight of the
    instances using the slot (the .pvs weights: screen coverage from the section, 57,600 = the whole view), lightmaps
    (kinds 9 / 12, low-frequency: their 32-pixel copy shows less) at a third, sign textures `always` first, and a
    bonus for slots the neighbouring sections keep (fewer swaps at section boundaries)."""
    r = fm3track._Rd(d)
    r.take("III"); r.take("HH")
    sec_at = r.o
    secs = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
    sec_end = r.o
    nt = r.take("I")
    slot_id = [struct.unpack_from(">I", d, r.o + 28 * k)[0] for k in range(nt)]
    slot_kind = [struct.unpack_from(">I", d, r.o + 28 * k + 24)[0] for k in range(nt)]
    r.o += 28 * nt
    for _ in range(r.take("I")):
        r.string()
    ni = r.take("I")
    inst_model = [struct.unpack_from(">H", d, r.o + 56 * i)[0] for i in range(ni)]
    r.o += 56 * ni
    model_tex = []
    for _ in range(r.take("I")):
        model_tex.append(r.vec("I"))
        r.vec("I"); r.take("16f"); r.take("4f")
    # the weights: after the extra instance and model, the environment instances, the stem, 2 bytes, strings
    r.o += 56
    r.vec("I"); r.vec("I"); r.take("16f"); r.take("4f")
    ne = r.take("I")
    r.o += 56 * ne
    r.string()
    r.o += 2
    for _ in range(r.take("I")):
        r.string()
    weights = [r.vec("H") for _ in range(r.take("I"))]
    out = bytearray(d[:sec_at]) + struct.pack(">I", len(secs))
    scores = []
    for j, (a, b, c, f) in enumerate(secs):
        w = weights[j] if j < len(weights) else []
        score = {}
        for k, i in enumerate(a):
            m = inst_model[i] if i < len(inst_model) else None
            if m is None or m >= len(model_tex):
                continue
            for t in model_tex[m]:
                score[t] = max(score.get(t, -1), w[k] if k < len(w) else 0)
        for t in score:
            if t < len(slot_kind) and slot_kind[t] in (9, 12):
                score[t] /= 3.0
            # signs whose text must read (the replaced /
            # branded textures): always streamed where listed
            if t < len(slot_id) and slot_id[t] in always:
                score[t] = float(1 << 40)
        scores.append(score)
    limit = budget_mb * 2 ** 20 if (sizes and budget_mb) else None

    def size(t):
        return sizes.get(slot_id[t], 0) if limit else 0

    def choose(c, key):
        order = sorted(range(len(c)), key=key)
        if limit is None:
            return {c[q] for q in order[:budget]}
        got, tot = set(), 0
        for q in order:
            if len(got) >= budget or tot + size(c[q]) > limit:
                continue
            got.add(c[q])
            tot += size(c[q])
        return got
    # the picks, then twice: a slot the neighbouring sections (lap order) keep gets a bonus of the section's top
    # weight, so a texture on an object still in view is not dropped and fetched again at the next section boundary
    # (issue 4: texture pop)
    picks = [None] * len(secs)
    for rnd in range(3):
        new = []
        for j, (a, b, c, f) in enumerate(secs):
            if len(c) <= budget and (limit is None or sum(size(t) for t in c) <= limit):
                new.append(set(c))
                continue
            sc = scores[j]
            top = max((v for v in sc.values() if v < (1 << 39)), default=1) or 1
            near = [picks[k] for k in (j - 1, j + 1) if 0 <= k < len(secs) and picks[k] is not None] if rnd else []
            new.append(choose(c, lambda q: (-(sc.get(c[q], -1) + 1.0 * top * sum(c[q] in pk for pk in near)), q)))
        picks = new
    cut = kept = 0
    mbs = []
    for j, (a, b, c, f) in enumerate(secs):
        keep = [q for q in range(len(c)) if c[q] in picks[j]]
        cut += len(c) - len(keep)
        c, f = [c[q] for q in keep], [f[q] for q in keep]
        kept += len(c)
        mbs.append(sum(size(t) for t in c) / 2 ** 20)
        for fmt, v in (("H", a), ("H", b), ("I", c), ("B", f)):
            out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
    out += d[sec_end:]
    log(rep, f"  .pvs: streamed texture lists cut to {budget} slots" + (f" / {budget_mb} MB" if limit else "") +
             f" per section ({cut} entries dropped, {kept} kept; {len(always)} sign textures always kept" +
             (f"; MB per section max {max(mbs):.1f}" if limit else "") + ")")
    return bytes(out)


# -- environment files --------------------------------------------------------------------------------
def static_cube(d, name):
    """FM3's staticCarCubemap.xpr with its texture fetch constant's exp_adjust 1 (x2) cleared. The AI
    cars reflect the track's static car cube map (the player's car FM4's realtime one): FM3's is an LDR 256x256 DXT5
    cube read x2, FM4's are HDR (2_10_10_10_AS_16_16_16_16, exp_adjust 4) about as bright as FM3's without the x2,
    and under FM4's car shader the AI cars read as chrome. Offline A/B on frame captures (frame-14050, Rally di
    Positano: the AI cars' cube-map share of their brightness 101 -> 46 of 255; FM4 Amalfi Coast's, frame-6910: 40).
    XPR2 [V]: 'XPR2', header size, data size (the data follows at 12 + header size), resource count; one TXCM
    record (offset from byte 12, size 0x34): an .xds header (D3DBaseTexture, the fetch constant at 0x1C)."""
    magic, head, size, count = struct.unpack_from(">4sIII", d, 0)
    kind, off, rsize, _ = struct.unpack_from(">4sIII", d, 16)
    if magic != b"XPR2" or len(d) != 12 + head + size or count != 1 or kind != b"TXCM" or rsize != 0x34:
        raise SystemExit(f"{name}: not FM3's one-texture XPR2 car cube ({magic!r}, {count} resources, {kind!r})")
    at = 12 + off + 0x1C + 12                       # the fetch constant's dword 3 (file offset 100)
    f = Fetch(struct.unpack_from(">6I", d, at - 12))
    if (f.dwords[0], f.format, f.dimension, f.width, f.height, f.exp_adjust) != (0x82000002, 20, 3, 256, 256, 1):
        raise SystemExit(f"{name}: unexpected fetch constant {' '.join(f'{v:08X}' for v in f.dwords)} (FM3's: "
                         "82000002, a 256x256 DXT4_5 cube, exp_adjust 1)")
    out = bytearray(d)
    struct.pack_into(">I", out, at, f.dwords[3] & ~(0x3F << 13))
    return bytes(out)


def build(args):
    import xds
    xds.use_native()       # the C of the track importers, when the library is there; the same bytes
    cfg = ENVS[args.env]
    env = cfg["env"]
    out_root = Path(args.out) / args.env
    pack_root = out_root / "pack"
    pkg = pack_root / cfg["package"]
    if pkg.exists():
        shutil.rmtree(pkg)
    stage = Path(args.stage) if args.stage else out_root / "stage"
    rep, borrowed = [], []
    log(rep, f"== {args.env}: FM3 environment {env} (id {cfg['env_id']}), tracks {list(cfg['tracks'])} -> offer "
             f"{cfg['offer']}, package {cfg['package']}")
    main, loose = OrderedDict(), OrderedDict()
    fm3 = Path(cfg["fm3"])
    senv = src_env(cfg)
    fm3_env = ci(fm3, "Tracks", senv)
    ensure_art(cfg, rep)

    # database
    tabs = env_rows(cfg, rep, borrowed)
    patch = stage / f"{cfg['offer'] * 1000}_merge.slt"
    fm3track.write_patch(tabs, patch)
    main[f"media/db/patch/{patch.name}"] = patch.read_bytes()
    log(rep, "database: " + ", ".join(f"{t} {len(r)}" for t, r in tabs.items()))
    if cfg.get("fm4_relogo"):
        # FM4's own rows: plain UPDATEs after the merge (patches apply in ascending number), as the unicorn unlock does
        rl = cfg["fm4_relogo"]
        path = "GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Track_Logos%s\\" + rl["logo"] + ".tga"
        ids = ", ".join(str(t) for t in rl["tracks"])
        sql = [f"UPDATE Environments SET ImagePath='{path % ''}' WHERE Id={rl['env']};",
               f"UPDATE Tracks SET Logo='{path % ''}', LogoSmall='{path % '_SM'}' WHERE id IN ({ids});"]
        main[f"media/db/patch/{cfg['offer'] * 1000 + 1}_execute.sql"] = ("\r\n".join(sql) + "\r\n").encode("ascii")
        log(rep, f"database: FM4 environment {rl['env']} and tracks {ids} -> {rl['logo']}")
    loose.update(fm3track.event_races_loose(cfg["offer"], rep))   # the career Event List's races

    # environment files
    main[f"media/Tracks/{env}/TrackSettings.xml"] = track_settings(cfg, rep, borrowed)
    if args.cubemap.startswith("fm4:"):
        # test / stand-in: an FM4 environment's cube map
        cube = ci(fm3track.FM4_MEDIA, "tracks", args.cubemap[4:], "staticCarCubemap.xpr")
        borrowed.append(f"staticcarcubemap.xpr: FM4 {args.cubemap[4:]}'s")
        log(rep, f"staticcarcubemap.xpr BORROWED: FM4 {args.cubemap[4:]}'s")
        main[f"media/Tracks/{env}/staticcarcubemap.xpr"] = cube.read_bytes()
    else:
        cube = ci(fm3_env, "staticCarCubemap.xpr")
        main[f"media/Tracks/{env}/staticcarcubemap.xpr"] = static_cube(cube.read_bytes(), cube)
        log(rep, f"staticcarcubemap.xpr: FM3's ({cube.stat().st_size:,} bytes), exp_adjust 1 -> 0")
    smoke = ci(fm3_env, "smoke.dds")
    if smoke.is_file():
        main[f"media/Tracks/{env}/smoke.dds"] = smoke.read_bytes()

    # ribbons
    st = Counter()
    for tid, (rib, base, rev) in cfg["tracks"].items():
        rdir = f"Ribbon_{rib:02d}"
        for name in ("PreRaceCams.xml", "TrackSegCams.xml"):
            src_text = ci(fm3_env, rdir, name).read_text(encoding="latin-1")
            # (a player without FM3's title update: FM3's disc cameras; FM3 Ultimate Collection's Road Racing
            # Track Pack already carries the update's three files)
            if cfg.get("tu_cams") and Path(cfg["tu_cams"]).is_file():
                # FM3's title update's newer cameras for this ribbon, where it has them
                tz = FZip(cfg["tu_cams"])
                hit = next((i for i in tz.infos() if i.filename.lower() == f"tracks/{senv}/{rdir}/{name}".lower()), None)
                if hit:
                    src_text = tz.read(hit).decode("latin-1")
                    log(rep, f"  {rdir}/{name}: FM3's title update's")
            text = fm3track.convert_cams(src_text, st)
            if name == "PreRaceCams.xml" and cfg.get("prerace"):
                at = None
                if cfg["prerace"].get("at_start_line"):
                    sl = fm3_db(cfg).execute("SELECT StartLine FROM Tracks WHERE id=?", (tid,)).fetchone()[0]
                    at = sl
                text = prerace(cfg, rib, rev, text, rep, borrowed, start_fraction=at)
            if name == "TrackSegCams.xml" and cfg.get("segcams_donor"):
                text = segcams_merge(cfg, rib, rev, text, rep, borrowed)
            main[f"media/Tracks/{env}/{rdir}/{name}"] = text.encode("latin-1")
        main[f"media/Tracks/{env}/{rdir}/CollObjs.xml"] = ci(fm3_env, rdir, "CollObjs.xml").read_bytes()
        # AI (FM3's files under this environment's name)
        ai3, ai = fm3track.ai_name(senv, rib, rev), fm3track.ai_name(env, rib, rev)
        fm3_ai = ci(fm3, "AI", "Tracks")
        for ext in (".geo", ".seg", ".irt", ".pit"):
            p = ci(fm3_ai, ai3 + ext)
            if p.is_file():
                loose[f"AI/Tracks/{ai}{ext}"] = p.read_bytes()
        for lvl in ("Level1", "Level2", "Level3"):
            p = ci(fm3_ai, lvl, ai3 + ".bin")
            if p.is_file():
                loose[f"AI/Tracks/{lvl}/{ai}.bin"] = p.read_bytes()
        sp = ci(fm3_ai, "SegmentProfiles", ai3, "Default.bin")
        if sp.is_file():
            loose[f"AI/Tracks/SegmentProfiles/{ai}/default.bin"] = sp.read_bytes()
        # audio ribbon XML (named <env>Ribbon_NN*.xml)
        aud = ci(fm3, "Audio", "tracks", senv, rdir)
        for f in sorted(aud.iterdir()) if aud.is_dir() else []:
            loose[f"Audio/Tracks/{env}/{rdir.lower()}/{renamed(f.name, senv, env)}"] = f.read_bytes()
    log(rep, f"ribbons: cameras {st['converted']} converted to Version 3; CollObjs, AI and audio XML: FM3's")
    boxes = sizes = None
    for b in cfg["base_ribbons"]:
        rdir = f"Ribbon_{b:02d}"
        pvs = ci(fm3_env, rdir, f"{senv}_{b:02d}.pvs")
        col = ci(fm3_env, rdir, f"{senv}_track_{b:02d}.col")
        crowd = ci(fm3_env, rdir, f"{senv}_track_{b:02d}.crowd")
        if boxes is None:
            boxes = model_boxes(cfg)
        pv = pvs_bounds(pvs.read_bytes(), boxes, rep)
        if cfg.get("slot_kinds"):
            pv = pvs_slot_kinds(pv, cfg["slot_kinds"], rep)
        always = set(cfg.get("branding", {})) | {int(p.stem[3:], 16) for p in (art_dir(cfg) / "replacements").glob("_0x*.png")}
        if sizes is None:
            sizes = {}
            zf = FZip(ci(fm3, "Tracks", senv, "bin.zip"))
            for i in zf.infos():
                n = i.filename.lower()
                if n.startswith("_0x") and n.endswith(".bix"):
                    sizes[int(n[3:11], 16)] = sizes.get(int(n[3:11], 16), 0) + i.file_size
        if cfg.get("lookahead"):
            k, min_size, cap_mb = cfg["lookahead"]
            pv = pvs_lookahead(pv, boxes, k, min_size, rep, sizes, cap_mb)
        if cfg.get("stream_listed"):
            lo_hi = cfg.get("stream_listed_sections")
            pv = pvs_stream_listed(pv, cfg["stream_listed"], rep, sizes,
                                   range(lo_hi[0], lo_hi[1] + 1) if lo_hi else None)
        if cfg.get("level_lists"):
            pv = pvs_level_lists(pv, cfg["level_lists"], rep, sizes, cfg.get("far_reach"), cfg.get("sight_lists"))
        if args.stream_mb or args.stream_budget:
            pv = pvs_stream_budget(pv, args.stream_budget or 1 << 30, rep, always, sizes, args.stream_mb)
        else:
            log(rep, "  .pvs: FM3's streamed texture lists as they are (no cap: the bigger streaming pool)")
        if senv != env:
            pv, old = pvs_rename_stem(pv, f"{env}out")
            log(rep, f"  .pvs: render-file stem {old.decode('latin-1')!r} -> '{env}out'")
        main[f"media/Tracks/{env}/{rdir}/{env.lower()}_{b:02d}.pvs"] = pv
        main[f"media/Tracks/{env}/{rdir}/{env.lower()}_track_{b:02d}.crowd"] = crowd.read_bytes()
        loose[f"Tracks/{env}/{rdir}/{env.lower()}_track_{b:02d}.col"] = col.read_bytes()
        main[f"media/Tracks/{env}/{env}_ribbon{b:02d}.sh"] = probes(cfg, b, rep, borrowed)
    log(rep, f"base ribbons {cfg['base_ribbons']}: FM3's .pvs (version 24), .col, .crowd")
    # audio bank
    if args.audio.startswith("fm4:"):
        # test / stand-in: an FM4 environment's bank and ribbon files under this environment's names
        d = args.audio[4:]
        a4 = ci(fm3track.FM4_MEDIA, "audio", "tracks", d)
        for k in list(loose):
            if k.startswith(f"Audio/Tracks/{env}/"):
                del loose[k]
        for f in sorted(a4.rglob("*")):
            if f.is_file():
                rel = f.relative_to(a4).as_posix().lower().replace(d.lower(), env.lower())
                loose[f"Audio/Tracks/{env}/{rel}"] = f.read_bytes()
        borrowed.append(f"audio: FM4 {d}'s bank and ribbon files")
        log(rep, f"audio BORROWED: FM4 {d}'s bank and ribbon files")
    else:
        aud = ci(fm3, "Audio", "tracks", senv)
        for f in sorted(aud.iterdir()):
            if f.is_file():
                loose[f"Audio/Tracks/{env}/{f.name.lower()}"] = f.read_bytes()
                if senv != env:
                    # the bank also under this environment's name (the event project inside keeps FM3's name,
                    # which the game asks for too)
                    loose[f"Audio/Tracks/{env}/{renamed(f.name, senv, env).lower()}"] = f.read_bytes()
        log(rep, "audio: FM3's bank (.fev / .fsb) and ribbon XML; no decision zones (FM3 has none)")
    if cfg.get("host_env"):
        tz, tidx = fm3track.tex_zip()
        for dst, src in cfg.get("host_files", {}).items():
            main[dst] = tz.read(tidx[src.lower()], check=False)
            log(rep, f"{dst}: FM4's UI\\Textures.zip {src}")
            borrowed.append(f"{dst} = FM4's {src}")
    else:
        ui_art(cfg, main, rep, borrowed)

    # render archive
    arc_name = f"{env}_pri_65.zip"
    arc = stage / arc_name
    if args.reuse_archive and arc.is_file():
        log(rep, f"render archive: {arc} reused")
    else:
        convert_archive(cfg, arc, rep, args.effects)

    # package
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
    log(rep, "BORROWED from FM4 (temporary stand-ins):")
    for b in borrowed:
        log(rep, f"  - {b}")
    (out_root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    (out_root / "borrowed.json").write_text(json.dumps(borrowed, indent=1), encoding="utf-8")
    print(f"pack: {pkg}")
    return 0


def long_path(p):
    """Windows: `p` as an absolute \\\\?\\ path (an installed pack's files reach 170 characters below the user
    folder: a deep portable install passes MAX_PATH, as hzcar.long_path). Elsewhere: as is."""
    if os.name != "nt":
        return Path(p)
    s = os.path.abspath(str(p))
    if s.startswith("\\\\?\\"):
        return Path(s)
    return Path("\\\\?\\UNC\\" + s[2:] if s.startswith("\\\\") else "\\\\?\\" + s)


def install(args, remove=False):
    cfg = ENVS[args.env]
    fm3track.guard(args.root, args.allow_player_profile)
    pkg = long_path(Path(args.out) / args.env / "pack" / cfg["package"])
    dst, hdr = fm3track.content_paths(long_path(args.root), cfg["package"])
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


def cmd_grids(args):
    cfg = ENVS[args.env]
    rep = []
    tabs = env_rows(cfg, rep, [])
    for r in tabs["StartGridPositions"]:
        print(dict(r))
    for r in tabs["TurnSections"]:
        print(dict(r))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("--out", default=str(OUT))
    p.add_argument("--stage", help="where the render archive is written first (large)")
    p.add_argument("--reuse-archive", action="store_true", help="keep an already converted render archive")
    p.add_argument("--audio", default="fm3", help="fm3 | fm4:<Env> (an FM4 environment's bank, a stand-in)")
    p.add_argument("--effects", default="fm3", help="fm3 | fm4 (test: FM4's compiled effects of the same names)")
    # No cap by default: the game's streaming pool is 78 MB bigger, and
    # FM3's full lists (up to 91.5 MB a section) peak at 173 MB of its 201 MB with no allocation failure on all four
    # layouts. Before: 28 MB / 400 slots, for a pool of 123.5 MB.
    p.add_argument("--stream-mb", type=float, default=0.0,

                   help="cap: streamed texture megabytes per visibility section; 0 = none")
    p.add_argument("--stream-budget", type=int, default=0,
                   help="cap: streamed texture slots per visibility section; 0 = none")
    p.add_argument("--cubemap", default="fm3", help="fm3 | fm4:<Env> (test: an FM4 environment's car cube map)")
    for name in ("install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("env", choices=list(ENVS))
        p.add_argument("root")
        p.add_argument("--out", default=str(OUT))
        p.add_argument("--allow-player-profile", action="store_true")
    p = sub.add_parser("grids")
    p.add_argument("env", choices=list(ENVS))
    p = sub.add_parser("art", help="export the branded textures to data\\art\\fm3tracks\\<env>\\originals")
    p.add_argument("env", choices=list(ENVS))
    p = sub.add_parser("stage-art", help="the patches FM4ever Setup ships for the player's repaints")
    p.add_argument("env", choices=list(ENVS))
    p.add_argument("out", help="the bundle's data folder (patches go to <out>\\art\\fm3tracks\\<env>\\patches)")
    args = ap.parse_args()
    if args.cmd == "build":
        return build(args)
    if args.cmd in ("install", "uninstall"):
        return install(args, remove=args.cmd == "uninstall")
    if args.cmd == "art":
        return export_art(args)
    if args.cmd == "stage-art":
        return stage_art(args)
    return cmd_grids(args)


if __name__ == "__main__":
    sys.exit(main())
