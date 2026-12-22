#!/usr/bin/env python3
"""FM4 homespaces: list them, read and write their panorama textures, and build the
mod's homespaces from panoramas of FM4's own track locations (the mod author's tooling).

    python homespace.py list                                   the CHANGE HOMESPACE rows, folders, sizes
    python homespace.py pano-export <HomeSpaceNN | caff.bin> <out.png> [--step 4]
                                                               tone-mapped preview of a panorama
    python homespace.py pano-test <out.bin> [--template HomeSpace20]
                                                               our own test pattern, in FM4's encoding
    python homespace.py testpack build [--pano <caff.bin>] the "HomeSpace21" test pack
    python homespace.py testpack install|uninstall <content root>

  The mod's homespaces:
    python homespace.py room add <key> --pano <pano.hdr> --name N --short S --description D
                             [--location L] [--brightness F]   register / update a room
                             [--facing D]                      (scripts\\data\\homespaces.json);
                                                               --facing: the menus' default view
                                                               looks D degrees right of the F10's
    python homespace.py room list | room remove <key>
    python homespace.py build [--rooms k1,k2]                  ONE pack with every room:
                                                               data\\mods\\homespaces\\pack\\<package>
                                                               (names: hzstrings.py build); a room
                                                               with a "floor" block needs
                                                               scripts\\homespace\\homespace_floor.py
                                                               build, which runs this build; a room
                                                               with its own "pack" goes into that
                                                               package (the studio's, built by a
                                                               development tool)
    python homespace.py pack install|uninstall <content root> [--allow-player-profile] [--rooms k1,k2]
                                                               (refuses data\\user without the flag;
                                                               --rooms: those rooms' packages)
    python homespace.py dome <key>                             a room's own dome (its "dome" entry
                                                               in homespaces.json): walls, mesh, errors
    python homespace.py pano-calib <out.hdr>                   the direction calibration pattern
  Capture helpers (a development capture script uses them):
    python homespace.py race install <root> <track> [--at=x,y,z] [--behind 25]
                                                               the opening race moved to <track>, its
                                                               grid moved to start the player's car
                                                               just short of the spot
    python homespace.py race uninstall <root>
    python homespace.py spots <track> [--count N] [--start F] [--span F] [--side S]
                                                               spots along a track's AI line

A panorama for `room add` is an equirectangular Radiance .hdr, 4096 x 2048, in "viewer" layout (its
first view - the menus' default view behind the car - at the centre column, turning right to the
right, the zenith on top), with an optional <pano>.json from scripts\\homespace\\panorama.py stitch
(the source track, the capture's height, the game's exposure and tone curve there) or, for an
outside panorama (a CC0 HDRI, a 360-degree photo), from panorama.py import (the camera's height,
the light's direction, the credit and licence).

Evidence and results.  Stdlib only; game files are read from the
player's own extraction (data\\extracted\\disc1) at run time, nothing from the game is stored here.

Panorama format [V]: the room is a 4096 x 2048 equirectangular image on a dome mesh
(`SKY_HSxx_Skydome_*`, shader `HS_SKY_DIFF_HDRI_SHAD_1`), stored in the render archive as a CAFF
single texture `_0x00000001.bin`: CAFF header, a 'texture' record (format word at +0x18 =
0x1A200186: k_8_8_8_8, endian 8in32; width / height u16 at +0x24), then the tiled level, the last
w*h*4 bytes of the file.  Texels are LogLuv-encoded (TrackSettings.xml `imageBasedLighting
LogLuvEncode="1"`): components c0 = u, c1 = v (chromaticity), c2 / c3 = Le = 2*log2(Y) + 127 as
integer and fraction bytes, with (Xp, Y, XYZp) = rgb * M below.  M and its inverse are the published
"LogLuv / NAO32" HDR encoding's (Heavenly Sword, GDC 2007 era write-ups), identified from our bytes:
a neutral white encodes to u*255 = 60.8, v*255 = 199; The Hangar's means are 59.7 / 198.8, and
decoding with them gives a neutral photo of the room.
"""
import argparse
import math
import os
import shutil
import sqlite3
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fzip                                              # noqa: E402
import hzcar_db                                          # noqa: E402
import xds                                               # noqa: E402
from fm3track import content_header, content_paths       # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
MEDIA = DATA / "extracted" / "disc1" / "media"
FM4_DB = MEDIA / "db" / "gamedb.slt"

M = ((0.2209, 0.3390, 0.4184), (0.1138, 0.6780, 0.7319), (0.0102, 0.1130, 0.2969))
M_INV = ((6.0014, -2.7008, -1.7996), (-1.3320, 3.1029, -5.7721), (0.3008, -1.0882, 5.6268))

LIST_QUERY = ("SELECT Tracks.id as Id, Tracks.DisplayName AS DisplayName, LogoSmall, Description, "
              "Tracks.MediaName, ThumbImageName, Environments.DisplayName AS EnvName FROM Tracks INNER JOIN "
              "Environments ON Tracks.EnvironmentId=Environments.ID WHERE IsHomespace=1")   # 0x82036908


# -- panorama texture -----------------------------------------------------------------------------
def caff_texture(data):
    """(header bytes, format word, width, height, GPU bytes) of a CAFF single texture."""
    i = data.find(b"texture\x00")
    if i < 0:
        raise ValueError("no 'texture' record")
    fw = struct.unpack_from(">I", data, i + 0x18)[0]
    w, h = struct.unpack_from(">HH", data, i + 0x24)
    size = w * h * 4
    if fw & 0x3F != 6 or len(data) < size:
        raise ValueError(f"unexpected texture: format word {fw:08X}, {w}x{h}")
    return data[:len(data) - size], fw, w, h, data[len(data) - size:]


def panorama_bytes(spec):
    """A HomeSpaceNN folder name (its `_0x00000001.bin`) or a CAFF file."""
    p = Path(spec)
    if p.is_file():
        return p.read_bytes()
    z = fzip.FZip(MEDIA / "tracks" / spec / "bin.zip")
    names = [i.filename for i in z.infos() if i.filename.startswith("_0x") and i.filename.endswith(".bin")]
    big = max(names, key=lambda n: z.find(n).file_size)
    return z.read(big)


def logluv_texel(rgb):
    r, g, b = (max(c, 1e-6) for c in rgb)
    xp, y, s = (r * M[0][k] + g * M[1][k] + b * M[2][k] for k in range(3))
    le = min(max(2.0 * math.log2(y) + 127.0, 0.0), 255.996)
    hi = int(le)
    lo = int(round((le - hi) * 255.0))
    if lo > 255:
        hi, lo = hi + 1, 0
    return bytes((min(255, round(xp / s * 255)), min(255, round(y / s * 255)), hi, lo))


def logluv_rgb(c0, c1, c2, c3):
    u, v = c0 / 255.0, max(c1 / 255.0, 1e-4)
    y = 2.0 ** ((c2 + c3 / 255.0 - 127.0) / 2.0)
    s = y / v
    vec = (u * s, y, s)
    return [max(0.0, sum(vec[k] * M_INV[k][c] for k in range(3))) for c in range(3)]


def cmd_pano_export(args):
    _, fw, w, h, gpu = caff_texture(panorama_bytes(args.source))
    lin = xds.untile(xds.endian_swap(gpu, (fw >> 6) & 3), w, h, w, 4)
    step = args.step
    ow, oh = w // step, h // step
    px = []
    for y in range(oh):
        base = y * step * w * 4
        for x in range(ow):
            o = base + x * step * 4
            px.append(logluv_rgb(*lin[o:o + 4]))
    lum = sorted(0.2126 * r + 0.7152 * g + 0.0722 * b for r, g, b in px)
    key = lum[len(lum) // 2] or 1e-6
    img = bytearray()
    for rgb in px:
        for c in rgb:
            c = c / key * 0.25
            img.append(int(255 * (c / (1 + c)) ** (1 / 2.2)))
        img.append(255)
    xds.write_png(Path(args.out), ow, oh, bytes(img))
    print(f"{args.source}: {w}x{h}, format word {fw:08X}; median luminance {key:.4f}, "
          f"99th percentile {lum[int(len(lum) * 0.99)]:.3f} -> {args.out} ({ow}x{oh})")


def test_pattern(w, h):
    """A grey studio with eight coloured bands round the horizon, four lights 50-56 degrees up and an
    angle-space checkerboard floor: unmistakably ours in game (run 7)."""
    cache = {}

    def tx(rgb):
        if rgb not in cache:
            cache[rgb] = logluv_texel(rgb)
        return cache[rgb]

    def hsv(hh, s, v):
        i, f = int(hh * 6) % 6, hh * 6 - int(hh * 6)
        p, q, t = v * (1 - s), v * (1 - f * s), v * (1 - (1 - f) * s)
        return [(v, t, p), (q, v, p), (p, v, t), (p, q, v), (t, p, v), (v, p, q)][i]

    lin = bytearray()
    for y in range(h):
        elev = 90.0 - (y + 0.5) / h * 180.0
        segs = []
        if elev > 0:
            base = round(0.35 + 0.65 * elev / 90.0, 3)
            if elev < 14.0:
                segs = [(w * k // 8, w * (k + 1) // 8, hsv(k / 8, 0.85, 0.9)) for k in range(8)]
            else:
                segs = [(0, w, (base, round(base * 0.98, 3), round(base * 0.95, 3)))]
                if 48.0 < elev < 58.0:
                    for k in range(4):
                        x0 = int((k * 90 + 35) / 360 * w)
                        segs.append((x0, x0 + int(20 / 360 * w), (6.0, 6.0, 5.6)))
        else:
            row = int(-elev / 6.0)
            segs = [(w * k // 48, w * (k + 1) // 48, (0.42,) * 3 if (k + row) % 2 else (0.22,) * 3)
                    for k in range(48)]
        line = bytearray(w * 4)
        for x0, x1, c in segs:
            line[x0 * 4:x1 * 4] = tx(tuple(c)) * (x1 - x0)
        lin += line
    return lin


def cmd_pano_test(args):
    head, fw, w, h, _ = caff_texture(panorama_bytes(args.template))
    raw = bytearray(w * h * 4)
    xds.tile_into(raw, test_pattern(w, h), w, h, w, 4)
    Path(args.out).write_bytes(head + bytes(xds.endian_swap(raw, (fw >> 6) & 3)))
    print(f"{args.out}: {w}x{h} test panorama in {args.template}'s container")


# -- list -----------------------------------------------------------------------------------------
PACK21_PATCH = DATA / "research" / "dlc21x" / "0015_pri_65" / "media" / "db" / "patch" / "21000_merge.slt"


def cmd_list(args):
    # the Launch Track Pack's rows too (environments 14 and 62), when its extraction is there
    pats = hzcar_db.default_fm4_patches() + ([PACK21_PATCH] if PACK21_PATCH.is_file() else [])
    db, _ = hzcar_db.merged_db(FM4_DB, pats)
    rows = db.execute(LIST_QUERY.replace(" FROM Tracks", ", Tracks.EnvironmentId AS Env, Active FROM Tracks")).fetchall()
    print(f"{len(rows)} rows of the CHANGE HOMESPACE query (0x82036908), in the order the game lists them:")
    for r in rows:
        folder = MEDIA / "tracks" / r[4]
        size = sum(p.stat().st_size for p in folder.rglob("*") if p.is_file()) if folder.is_dir() else 0
        print(f"  track {r[0]}  env {r[7]}  {r[4]:12s} art {r[5]:12s} Active {r[8]}  folder {size:>12,} bytes")
    used = {t for (t,) in db.execute("SELECT id FROM Tracks WHERE id BETWEEN 300 AND 330")}
    print("free HomeSpaceNN track ids (306 + NN):", [306 + n for n in range(1, 21) if 306 + n not in used])
    envs = {e for (e,) in db.execute("SELECT Id FROM Environments")}
    print("free environment ids up to 62:", [e for e in range(1, 63) if e not in envs])


# -- test pack ------------------------------------------------------------------------------------
PACKAGE, OFFER = "4d530910540f0065", 4165
PACK_OUT = DATA / "mods" / "hs65test" / "pack"
SRC, NEW, TRACK_ID, ENV_ID = "HomeSpace20", "HomeSpace21", 311, 40
TRACK_COLS = ("id, DisplayName, ShortDisplayName, MediaName, RibbonIndex, ReverseIndex, Length, "
              "DefaultStartGridPositionsId, FlyingStartPosId, Logo, LogoSmall, IsRealWorld, IsReverse, IsHomespace, "
              "Active, MiniRibbonPath, ContentId, IsPurchased, MPSortOrder, MPPitProfile, RibbonConfiguration, "
              "CarsPerUniverse, Renderable, DriftScoreScalar, StartLine, FinishLine, XMirror321, IsInstalled, "
              "EnvironmentId, WinningsScalar, QuickRaceLapCountKinect, QuickRaceLapCount, RichPresence, SatImageName")


def test_sql():
    offer_id = int(PACKAGE, 16)
    src_cols = TRACK_COLS.replace("id, DisplayName, ShortDisplayName, MediaName", f"{TRACK_ID}, '_&3381834701', "
                                  f"'_&3381847154', '{NEW}'").replace("IsHomespace", "1").replace(
        "EnvironmentId", str(ENV_ID))
    return f"""-- FM4ever TEST (homespaces), test profiles only: homespace {NEW} as track {TRACK_ID}
-- (the cut HomeSpace05's id) and environment {ENV_ID} (its environment slot), cloned from The Warehouse
-- (track 326, environment 61); names "Garage" (IDS_DisplayName_303 / IDS_DisplayName_30).
INSERT OR REPLACE INTO Environments (Id, Location, ImagePath, MediaName, DisplayName, ShortDisplayName, ThumbImageName, Description, CountryId, ShowOnMap, MapX, MapY)
  SELECT {ENV_ID}, Location, ImagePath, '{NEW}', '_&167418708', '_&167437819', ThumbImageName, '_&167396982', CountryId, 0, 0.0, 0.0 FROM Environments WHERE Id=61;
INSERT OR REPLACE INTO Tracks ({TRACK_COLS})
  SELECT {src_cols} FROM Tracks WHERE id=326;
-- A new environment must be known content: an offer of this package (PubOfferingID = its .puboffer,
-- LicenseMask 0) mapped as ContentType 3, as the Launch Track Pack (offer 21) does.  Without these two
-- rows the game shows a DLC banner and "CONTENT NOT AVAILABLE" (run 5).
INSERT OR REPLACE INTO ContentOffers (ID, OfferId, DisplayName, Description, PubOfferingID, LicenseLevel, LicenseMask, IsDLC, ImagePath, ThumbPath, IsInstalled, IsPurchased, IsVIP, Hidden, IsALaCarte, SeasonPassOffer)
  VALUES ('{PACKAGE.upper()}', {offer_id}, '_&167418708', '_&167418708', {OFFER}, 2, 0, 1, '', '', 0, 0, 0, 1, 0, 0);
INSERT OR REPLACE INTO ContentOffersMapping (Id, OfferId, ContentId, ContentType) VALUES ({OFFER * 10}, {offer_id}, {ENV_ID}, 3);
"""


def testpack_build(args):
    pkg = PACK_OUT / PACKAGE
    if pkg.exists():
        shutil.rmtree(pkg)
    dz = pkg / "Media" / "DLCZips"
    loose = dz / f"{OFFER}_pri_65"
    (loose / "media" / "db" / "patch").mkdir(parents=True)
    (pkg / "Media" / f"{OFFER}.puboffer").write_bytes(b" \r\n")
    sql = test_sql()
    (loose / "media" / "db" / "patch" / f"{OFFER * 1000 + 999}_execute.sql").write_bytes(sql.encode("ascii"))
    db, _ = hzcar_db.merged_db(FM4_DB, hzcar_db.default_fm4_patches())
    db.executescript(sql)
    print("CHANGE HOMESPACE rows with the pack:", [r[0] for r in db.execute(LIST_QUERY)])
    pano = Path(args.pano).read_bytes() if args.pano else None
    if pano is None:
        head, fw, w, h, _ = caff_texture(panorama_bytes(SRC))
        raw = bytearray(w * h * 4)
        xds.tile_into(raw, test_pattern(w, h), w, h, w, 4)
        pano = head + bytes(xds.endian_swap(raw, (fw >> 6) & 3))
    # render archive at game:\Media\Tracks\HomeSpace21\bin\ (zipmount.xml); entries also under the new
    # name, since the visibility file names the render stem (HomeSpace20out) and .stx takes the folder's
    z = fzip.FZip(MEDIA / "tracks" / SRC / "bin.zip")
    ents = []
    for info in z.infos():
        n = info.filename
        if n.endswith(("build_report.html", "buildNumber.txt", "VersionData.xml")):
            continue
        data = pano if n == "_0x00000001.bin" else z.read(info)
        ents.append((n, data))
        if n.startswith(SRC):
            ents.append((NEW + n[len(SRC):], data))
    fzip.write_zip(dz / f"{NEW}_pri_65.zip", ents)
    (dz / "zipmount.xml").write_bytes(
        ('<zipmount>\r\n'
         f'   <zip Name="{NEW}_pri_65.zip" Mount="game:\\Media\\Tracks\\{NEW}\\bin\\" '
         f'AltRootPath="game:\\Media\\Tracks\\{NEW}\\bin\\" ShouldCache="0" />\r\n'
         '</zipmount>\r\n').encode("ascii"))
    lo, ln = SRC.lower(), NEW.lower()
    src = MEDIA / "tracks" / SRC
    fzip.write_zip(dz / f"{OFFER}_pri_65.zip", [
        (f"media/Tracks/{NEW}/TrackSettings.xml", (src / "TrackSettings.xml").read_bytes()),
        (f"media/Tracks/{NEW}/Ribbon_00/{ln}_00.pvs", (src / "Ribbon_00" / f"{lo}_00.pvs").read_bytes()),
        (f"media/Tracks/{NEW}/Ribbon_00/{ln}_track_00.crowd", (src / "Ribbon_00" / f"{lo}_track_00.crowd").read_bytes()),
        (f"media/Tracks/{NEW}/Ribbon_00/collobjs.xml", (src / "Ribbon_00" / "collobjs.xml").read_bytes())])
    col = loose / "media" / "Tracks" / NEW / "Ribbon_00"
    col.mkdir(parents=True)
    shutil.copy(src / "Ribbon_00" / f"{lo}_track_00.col", col / f"{ln}_track_00.col")
    ai_src, ai = MEDIA / "AI" / "Tracks", loose / "media" / "AI" / "Tracks"
    ai.mkdir(parents=True)
    for ext in (".geo", ".irt", ".seg"):
        shutil.copy(ai_src / f"Homespace20_00{ext}", ai / f"Homespace21_00{ext}")
    for lv in ("Level1", "Level2", "Level3"):
        (ai / lv).mkdir()
        f = next(p for p in (ai_src / lv).iterdir() if p.name.lower() == f"{lo}_00.bin")
        shutil.copy(f, ai / lv / f"{ln}_00.bin")
    seg = ai / "SegmentProfiles" / f"{ln}_00"
    seg.mkdir(parents=True)
    shutil.copy(ai_src / "SegmentProfiles" / f"{lo}_00" / "default.bin", seg / "default.bin")
    (PACK_OUT / f"{PACKAGE}.header").write_bytes(content_header(PACKAGE, f"FM4ever TEST: homespace {NEW}", 1))
    for p in sorted(pkg.rglob("*")):
        if p.is_file():
            print(f"  {p.stat().st_size:>12,} {p.relative_to(pkg)}")


def guard(root, allow=False):
    if Path(root).resolve() == (DATA / "user").resolve() and not allow:
        raise SystemExit("refusing data\\user (the player's save): use a test profile, or pass "
                         "--allow-player-profile if the user asked for it (back up first)")


# -- capture helpers: the opening race on another track, spots along a track ----------
RACE_PACKAGE, RACE_OFFER = "4d53091054720000", 4720
OPENING_RACE = 1053   # Races row of the test profile's opening race


PORTS = {"patches": [], "ai": []}   # a profile's installed port packs (DB patches, AI-line folders); see port_packs


def port_packs(root):
    """The DB patches and AI-line folders of the port packs (FM3 / FM1 tracks) installed in a profile,
    so the capture helpers know a port's Tracks rows, start grid and AI line. Each pack's
    `<offer>_pri_65.zip` holds media\\db\\patch\\<n>_merge.slt, its `<offer>_pri_65` folder the AI lines."""
    pkgs = content_paths(root, "x")[0].parent
    out = DATA / "mods" / "hs72" / "ports"
    patches, ai = [], []
    for zp in sorted(pkgs.glob("*/Media/DLCZips/[0-9]*_pri_65.zip")):
        z = fzip.FZip(zp)
        for i in z.infos():
            low = i.filename.lower()
            if low.startswith("media/db/patch/") and low.endswith((".slt", ".sql")):
                dst = out / Path(i.filename).name
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(z.read(i.filename))
                patches.append(dst)
        folder = zp.with_suffix("") / "Media" / "AI" / "Tracks"
        if folder.is_dir():
            ai.append(folder)
    PORTS["patches"], PORTS["ai"] = patches, ai


def race_db(track_id):
    """The game's database (disc, title update, FM4 DLC patches); with a port's rows too when the
    track is one of a profile's installed ports (port_packs)."""
    db, _ = hzcar_db.merged_db(FM4_DB, hzcar_db.default_fm4_patches())
    if PORTS["patches"] and db.execute("SELECT 1 FROM Tracks WHERE id=?", (track_id,)).fetchone() is None:
        db, _ = hzcar_db.merged_db(FM4_DB, hzcar_db.default_fm4_patches() + PORTS["patches"])
    return db


def track_row(track_id):
    db = race_db(track_id)
    db.row_factory = sqlite3.Row
    r = db.execute("SELECT * FROM Tracks WHERE id=?", (track_id,)).fetchone()
    if r is None:
        raise SystemExit(f"no Tracks row {track_id}")
    return r


PLAYER_GRID_SLOT = 4   # the opening race's player starts 5th (StartIndex 4; seen: 38 m back on track 240)


def grid_shift(track_id, at, behind):
    """How far to move the track's start grid back (metres along the AI line) so the player's slot
    is `behind` metres short of the spot `at` (x, y, z): the game draws and streams the track
    around the player's car, so a capture's spot must be near it (panorama.cpp)."""
    r, pts, _ = ai_line(track_id)
    length = 0.0
    along = [0.0]
    for i in range(1, len(pts)):
        length += math.dist(pts[i - 1], pts[i])
        along.append(length)
    length += math.dist(pts[-1], pts[0])
    i = min(range(len(pts)), key=lambda k: math.dist(pts[k], at))
    db = race_db(track_id)
    grid = r["DefaultStartGridPositionsId"]
    back = db.execute("SELECT MetersBackFromStartLine FROM StartGridPositions WHERE id=? AND StartIndex=?",
                      (grid, PLAYER_GRID_SLOT)).fetchone()[0]
    target = ((length - along[i]) + behind) % length
    return grid, target - back, math.dist(pts[i], at), along[i], length


def cmd_race(args):
    """A test pack whose DB patch moves the opening race (Races 1053) to another track, as
    fm3track.py testpack does: a capture run (-ToRace) then starts on that track; with --at the
    start grid moves along the track so the player's car starts just short of that spot."""
    out = DATA / "mods" / "hs72" / "race"
    pkg = out / RACE_PACKAGE
    if args.action == "install":
        guard(args.root)
        port_packs(args.root)
        r = track_row(args.track)
        if pkg.exists():
            shutil.rmtree(pkg)
        patch = pkg / "Media" / "DLCZips" / f"{RACE_OFFER}_pri_65" / "media" / "db" / "patch"
        patch.mkdir(parents=True)
        (pkg / "Media" / f"{RACE_OFFER}.puboffer").write_bytes(b" \r\n")
        sql = f"UPDATE Races SET TrackId={args.track} WHERE Id={OPENING_RACE};"
        if args.at:
            at = tuple(float(v) for v in args.at.split(",")[:3])
            grid, shift, off_line, along, length = grid_shift(args.track, at, args.behind)
            sql += (f"\nUPDATE StartGridPositions SET MetersBackFromStartLine = "
                    f"MetersBackFromStartLine + {shift:.2f} WHERE id={grid};")
            print(f"the spot is {along:.0f} m into the {length:.0f} m lap, {off_line:.1f} m from the "
                  f"AI line: the grid moves {shift:.0f} m back, the player's car starts "
                  f"~{args.behind:.0f} m short of it")
        (patch / f"{RACE_OFFER * 1000 + 999}_execute.sql").write_bytes(sql.encode("ascii"))
        (out / f"{RACE_PACKAGE}.header").write_bytes(
            content_header(RACE_PACKAGE, f"FM4ever TEST: opening race on track {args.track}", 1))
        dst, hdr = content_paths(args.root, RACE_PACKAGE)
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(pkg, dst)
        hdr.parent.mkdir(parents=True, exist_ok=True)
        hdr.write_bytes((out / f"{RACE_PACKAGE}.header").read_bytes())
        print(f"installed {dst}: the opening race on track {args.track} ({r['MediaName']}, ribbon "
              f"{r['RibbonIndex']})")
    else:
        guard(args.root)
        dst, hdr = content_paths(args.root, RACE_PACKAGE)
        if dst.exists():
            shutil.rmtree(dst)
        if hdr.exists():
            hdr.unlink()
        print(f"removed {dst}")


def ai_line(track_id):
    """The track's AI line in the game's world: [(x, y, z)], y up; world = AI (x, z, y) (checked on
    the opening race: the car on the grid stands 3.6 m beside its nearest waypoint, its yaw 67.0
    degrees, the line's there 66.9)."""
    from fm4track import read_mlp
    r = track_row(track_id)
    name = f"{r['MediaName']}_{r['RibbonIndex']:02d}" + ("_R" if r["IsReverse"] else "")
    path = None
    for folder in [MEDIA / "AI" / "Tracks"] + PORTS["ai"]:
        path = next((p for p in folder.iterdir() if p.name.lower() == name.lower() + ".geo"), None)
        if path is not None:
            break
    if path is None:
        raise SystemExit(f"no AI line {name}.geo")
    m = read_mlp(path.read_bytes())
    pts = [(x, z, y) for x, y, z in zip(m["fWaypointX"], m["fWaypointY"], m["fWaypointZ"])]
    lat = [(x, z, y) for x, y, z in zip(m["fNormalX"], m["fNormalY"], m["fNormalZ"])]
    return r, pts, lat


def cmd_spots(args):
    """Spots along a track's AI line, as fm4_debug_panorama takes them: 'x,y,z,yaw,name|...'
    (the ground on the line, the first view along the track; --side moves them across the road,
    in half road widths, + to the right)."""
    r, pts, lat = ai_line(args.track)
    n = len(pts)
    out = []
    for k in range(args.count):
        i = int((args.start + args.span * k / args.count) * n) % n
        j = (i + 3) % n
        d = [pts[j][a] - pts[i][a] for a in range(3)]
        yaw = math.degrees(math.atan2(d[0], d[2]))
        p = [pts[i][a] + args.side * lat[i][a] for a in range(3)]
        out.append(f"{p[0]:.2f},{p[1]:.2f},{p[2]:.2f},{yaw:.1f},{args.prefix}{k:02d}")
    print("|".join(out))


def testpack_install(args):
    guard(args.root)
    dst, hdr = content_paths(args.root, PACKAGE)
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(PACK_OUT / PACKAGE, dst)
    hdr.parent.mkdir(parents=True, exist_ok=True)
    hdr.write_bytes((PACK_OUT / f"{PACKAGE}.header").read_bytes())
    print(f"installed {dst}")


def testpack_uninstall(args):
    guard(args.root)
    dst, hdr = content_paths(args.root, PACKAGE)
    if dst.exists():
        shutil.rmtree(dst)
    if hdr.exists():
        hdr.unlink()
    print(f"removed {dst}")


# -- the homespace builder ------------------------------------------------------------
# The rooms are the mod author's: scripts\data\homespaces.json lists them (names, ids, where each
# panorama came from); `room add` registers one, `build` makes ONE content package holding every
# registered room (their names go into the shared strings pack: hzstrings.py reads the same file -
# string tables are whole-file replacements, so all new names must live in one pack).
REGISTRY72 = Path(__file__).resolve().parent / "homespaces.json"
PACK72_OUT = DATA / "mods" / "homespaces"
# Preview builds of candidates (pre-race spots) use their own registry and output, so
# the real rooms and pack are untouched: FM4_HOMESPACES_JSON / FM4_HOMESPACES_OUT.
if os.environ.get("FM4_HOMESPACES_JSON"):
    REGISTRY72 = Path(os.environ["FM4_HOMESPACES_JSON"]).resolve()
if os.environ.get("FM4_HOMESPACES_OUT"):
    PACK72_OUT = Path(os.environ["FM4_HOMESPACES_OUT"]).resolve()
DOME_TEMPLATE = "HomeSpace03"         # The Hangar: one dome object, the shape Mountain Pass's dome has
DOME_OBJECT = "SKY_HS03_Skydome_010"
SETTINGS_TEMPLATE = "HomeSpace07"     # Mountain Pass: an outdoor homespace's TrackSettings.xml
TRACK_TEMPLATE, ENV_TEMPLATE = 313, 42    # Mountain Pass's Tracks / Environments rows
ART_TEMPLATE = "UI4/Logos/Home_Space_LG/Hom_Space_G_1.xds"   # 880 x 313, in media\UI\Textures.zip
ART_W, ART_H = 880, 313
# The cut homespaces' numbers: HomeSpace<NN> = track 306 + NN, environment
# 35 + NN (NN 1-8) or 41 + NN (9-20); art letter = the NN-th letter. 05 is the test.
FREE_SLOTS = (8, 9, 10, 11, 12, 14, 15, 16, 17, 18, 1, 6)
# Where the menu's camera looks: the dome's yaw (its vertices' atan2(x, z), degrees) seen right
# behind the car in the career home's default view (the front-left camera); a room's first view is
# put there. Calibrated in game with homespace.py pano-calib.
MENU_VIEW_YAW = 133.0
STRING_TABLE_ENV, STRING_TABLE_TRACK = "Environments", "Tracks"
# Set by scripts\homespace\homespace_floor.py when it runs this build with its own room step (rooms
# with a "floor" block); a plain build refuses those rooms.
FLOOR_BUILDER = False


def slot_ids(nn):
    return {"slot": nn, "track_id": 306 + nn, "env_id": 35 + nn if nn <= 8 else 41 + nn,
            "folder": f"HomeSpace{nn:02d}", "art": f"Hom_Space_{chr(64 + nn)}"}


def load_rooms():
    if REGISTRY72.is_file():
        import json
        return json.loads(REGISTRY72.read_text(encoding="utf-8"))
    return {"about": "Homespaces of the mod: homespace.py room add / build; hzstrings.py "
                     "adds their names to the shared strings pack.",
            "pack": {"package": "4d53091054720001", "offer": 4721,
                     "display": "FM4ever: homespaces"},
            "rooms": []}


def room_released(room):
    """Whether a room's names (and, with its own kit, the room) may go into shipped files (the choice):
    its "released". A room registered before the flag has none and counts as released (their names have
    always gone into the shared strings pack); `room add` writes "released": false for a new room."""
    return room.get("released", True) is not False


def released_rooms(reg=None):
    """The rooms whose names a strings pack carries: the released ones; every room with FM4EVER_UNRELEASED=1 (the
    development profiles, as fm3track's unreleased track and hzmakes' unreleased makes). load_rooms itself stays whole,
    so the tools that edit the registry never drop a room."""
    reg = reg or load_rooms()
    if os.environ.get("FM4EVER_UNRELEASED") == "1":
        return list(reg["rooms"])
    return [r for r in reg["rooms"] if room_released(r)]


def own_packages(reg=None):
    """The packages (lower case) of the rooms in released_rooms() that have one of their own (FM4ever Setup
    installs those, hzstrings.track_packs_stamp watches them)."""
    return {r["pack"]["package"].lower() for r in released_rooms(reg) if r.get("pack")}


def room_pack(reg, room):
    """The content package a room is built into: its own "pack" ({package, offer, display,
    mapping_base}; the studio) or the registry's shared one."""
    return room.get("pack") or reg["pack"]


def pack_groups(reg, rooms):
    """[(pack, [rooms])] in registry order of the packs' first rooms: one package per group."""
    groups = {}
    for r in rooms:
        p = room_pack(reg, r)
        groups.setdefault(p["package"], (p, []))[1].append(r)
    return list(groups.values())


def room_select_pano(room):
    """The panorama HOMESPACE SELECT's picture is cut from: the dome's, or the room's "select_pano" (a
    room whose models are not in its dome panorama: the studio, its car-cube panorama)."""
    return ROOT / room.get("select_pano", room["pano"])


def save_rooms(reg):
    import json
    REGISTRY72.write_text(json.dumps(reg, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")


def string_id(table, name):
    from strtable import key_hash
    return f"_&{(key_hash(table) << 16) | key_hash(name)}"


def room_strings(room):
    """{table: [(name, text)]} of a room, as hzstrings.py adds them."""
    e, t = room["env_id"], room["track_id"]
    return {STRING_TABLE_ENV: [(f"IDS_DisplayName_{e}", room["name"]),
                               (f"IDS_ShortDisplayName_{e}", room["short"]),
                               (f"IDS_Description_{e}", room["description"]),
                               (f"IDS_Location_{e}", room.get("location") or "UI Environments")],
            STRING_TABLE_TRACK: [(f"IDS_DisplayName_{t}", room["name"]),
                                 (f"IDS_ShortDisplayName_{t}", room["short"])]}


# -- reading a panorama (Radiance .hdr, flat or run-length scanlines) --------------------------------
def read_hdr_rgbe(path):
    """(width, height, rows): each row the RGBE bytes of one scanline (4 bytes a pixel)."""
    data = Path(path).read_bytes()
    at = data.index(b"\n\n") + 2
    end = data.index(b"\n", at)
    dims = data[at:end].split()
    if dims[0] != b"-Y" or dims[2] != b"+X":
        raise SystemExit(f"{path}: only -Y H +X W panoramas")
    h, w = int(dims[1]), int(dims[3])
    p = end + 1
    rows = []
    for _ in range(h):
        if w >= 8 and data[p] == 2 and data[p + 1] == 2 and (data[p + 2] << 8 | data[p + 3]) == w:
            p += 4
            chans = []
            for _c in range(4):
                out = bytearray()
                while len(out) < w:
                    n = data[p]
                    p += 1
                    if n > 128:
                        out += bytes((data[p],)) * (n - 128)
                        p += 1
                    else:
                        out += data[p:p + n]
                        p += n
                chans.append(out)
            row = bytearray(4 * w)
            for c in range(4):
                row[c::4] = chans[c]
            rows.append(bytes(row))
        else:
            rows.append(data[p:p + 4 * w])
            p += 4 * w
    return w, h, rows


def rgbe_float(r, g, b, e):
    if not e:
        return 0.0, 0.0, 0.0
    f = math.ldexp(1.0, e - 136)
    return (r + 0.5) * f, (g + 0.5) * f, (b + 0.5) * f


def write_hdr_rows(path, w, rows):
    with open(path, "wb") as f:
        f.write(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {len(rows)} +X {w}\n".encode("ascii"))
        for r in rows:
            f.write(r)


def rgbe_bytes(r, g, b):
    m = max(r, g, b)
    if m < 1e-32:
        return b"\0\0\0\0"
    mant, e = math.frexp(m)
    s = mant * 256.0 / m
    return bytes((min(255, int(r * s)), min(255, int(g * s)), min(255, int(b * s)), e + 128))


# -- the dome ----------------------------------------------------------------------------------------
def dome_vertices(data, name):
    """(offset of the first vertex, count) of a dome object's vertex block in a .rmb.bin: after its
    length-prefixed name, u32 2, u32 count, u32 stride 16; each vertex float3 position (big-endian)
    and two u16 texture coordinates (u, v; 0-65535 = 0-1)."""
    key = struct.pack(">I", len(name)) + name.encode("ascii")
    at = data.find(key)
    if at < 0:
        raise SystemExit(f"no object {name}")
    at += len(key)
    _, count, stride = struct.unpack_from(">3I", data, at)
    if stride != 16:
        raise SystemExit(f"{name}: vertex stride {stride}, not 16")
    return at + 12, count


def dome_u0(data, name):
    """U0 of the dome's mapping u = U0 - atan2(x, z) / 2pi (the median over its vertices; 0.8995 for
    FM4's 21 m dome)."""
    first, count = dome_vertices(data, name)
    vals = []
    for i in range(count):
        x, y, z, u, v = struct.unpack_from(">3f2H", data, first + 16 * i)
        if math.hypot(x, z) > 1.0 and 0.05 < v / 65535 < 0.95:
            vals.append((u / 65535 + math.atan2(x, z) / (2 * math.pi)) % 1.0)
    vals.sort()
    return vals[len(vals) // 2]


def dome_reproject(data, name, height):
    """The dome's v (polar) coordinates recomputed as an exact projection from (0, height, 0): the
    floor (y = 0) then shows the ground at its true scale for a panorama
    taken `height` above it, and every direction lands where it was seen. u
    (azimuth) stays FM4's. FM4's own dome is an artist's mapping: its floor
    projects from about 2.2 m, its walls' horizon sits at about 1.1 m."""
    out = bytearray(data)
    first, count = dome_vertices(data, name)
    for i in range(count):
        o = first + 16 * i
        x, y, z = struct.unpack_from(">3f", data, o)
        dy = y - height
        r = math.sqrt(x * x + dy * dy + z * z)
        v = 0.0 if r < 1e-6 else math.acos(max(-1.0, min(1.0, dy / r))) / math.pi
        struct.pack_into(">H", out, o + 14, min(65535, max(0, int(round(v * 65535)))))
    return bytes(out)


# -- a dome in the room's own shape -------------------------------
# The Hangar's dome is a floor disc out to ~6.5 m curving into a 10.5 m wall: a panorama of a place
# whose buildings stand 8-70 m away bends and smears on it as the menus' cameras move. A room with a
# "dome" entry in homespaces.json gets its own mesh instead: the floor (y = 0) out to where the
# ground meets the buildings in each direction, vertical walls there, a flat ceiling above; every
# vertex's texture coordinates are the exact direction it is seen in from the panorama's centre
# (0, height, 0). The mesh goes into the Hangar's dome object, whose layout the game accepts with
# other vertex / index counts (The Warehouse's dome, HS20).
DOME_COLUMNS = 320          # 1.125 degrees: 12.8 of the texture's 4096 columns
DOME_ERR_TEXELS = 0.35      # the rings' spacing: at most this much texture misplacement along a column
DOME_IDX_LIMIT = 65535      # one DRAW_INDX: 16-bit index count (VGT_DRAW_INITIATOR bits 16-31)
DOME_VTX_LIMIT = 65534      # 16-bit indices, 0xFFFF the strip restart
STEP_MAX_DEG, STEP_RATIO = 1.5, 1.25   # a ground-line jump this narrow and deep is a building corner
STEP_TEXTURE_DEG = 0.25                # the texture each side of a corner is taken this far from it
OUTLINE_MARGIN_DEG = 0.6               # an outline object's wall patch: this much wider than it


def ground_outline(points, height, max_m):
    """The walls in plan from the room's ground line: [(azimuth, x, z)] in the panorama's frame
    (azimuth radians right of its first view, x = r sin, z = r cos), r = height / tan(-elevation)
    where the ground meets the buildings (capped at max_m; at or above the horizon: max_m)."""
    out = []
    for az, el in sorted(points):
        r = max_m if el >= 0 else min(max_m, height / math.tan(math.radians(-el)))
        a = math.radians(az)
        out.append((a, r * math.sin(a), r * math.cos(a)))
    return out


def outline_distance(outline, az):
    """The distance from the centre to the outline (a closed polygon, straight walls between its
    points) along the azimuth az (radians, the panorama's frame)."""
    n = len(outline)
    dx, dz = math.sin(az), math.cos(az)
    for i in range(n):
        a0, x0, z0 = outline[i]
        a1, x1, z1 = outline[(i + 1) % n]
        if (az - a0) % (2 * math.pi) <= (a1 - a0) % (2 * math.pi):
            ex, ez = x1 - x0, z1 - z0
            den = dx * ez - dz * ex
            if abs(den) < 1e-12:
                return math.hypot(x0, z0)
            return (x0 * ez - z0 * ex) / den
    raise ValueError("azimuth outside the outline")


def smooth_outline(outline, width_deg, min_m, step=0.25):
    """The ground line as one smooth closed curve: the outline's distance sampled every `step`
    degrees and low-passed with a circular Hann window `width_deg` wide (no steps at the building
    corners), then lifted off `min_m` with a smooth maximum (1 m soft knee), so no wall comes nearer
    than the menus' cameras' orbit (min_m 0: not lifted). Returns a function az (radians, the
    panorama's frame) -> distance (linear between the samples)."""
    n = int(round(360.0 / step))
    r0 = [outline_distance(outline, math.radians(-180.0 + i * step)) for i in range(n)]
    m = max(1, int(round(width_deg / 2.0 / step)))
    k = [0.5 * (1.0 + math.cos(math.pi * j / m)) for j in range(-m + 1, m)]
    tot = sum(k)
    table = []
    for i in range(n):
        r = sum(k[j + m - 1] * r0[(i + j) % n] for j in range(-m + 1, m)) / tot
        table.append(r if min_m <= 0 else 0.5 * (r + min_m + math.sqrt((r - min_m) ** 2 + 4.0)))

    def dist(az):
        x = ((math.degrees(az) + 180.0) % 360.0) / step
        i = int(x) % n
        f = x - int(x)
        return table[i] + (table[(i + 1) % n] - table[i]) * f
    return dist


def ground_steps(points, height, max_m):
    """The building corners in a ground line: consecutive points at most STEP_MAX_DEG apart whose
    distances differ by STEP_RATIO or more (a near wall ending against a far one), as (the middle
    azimuth in radians, r on the high-azimuth side, r on the low side)."""
    steps = []
    gl = sorted(points)
    for (a0, e0), (a1, e1) in zip(gl, gl[1:]):
        r0, r1 = (max_m if e >= 0 else min(max_m, height / math.tan(math.radians(-e))) for e in (e0, e1))
        if a1 - a0 <= STEP_MAX_DEG and max(r0, r1) / min(r0, r1) >= STEP_RATIO:
            steps.append((math.radians((a0 + a1) / 2), r1, r0))
    return steps


def sector_weight(shape):
    """A hybrid dome's "sectors" [[from, to, "stepped" | "smooth"], ...] (degrees right of the
    panorama's first view, covering -180 to 180 in order) as a function az (radians) -> 0 (stepped
    walls) .. 1 (smooth walls), the change between two sectors spread over "blend_deg" (default 6)
    centred on their border with a smoothstep; None without sectors."""
    secs = shape.get("sectors")
    if not secs:
        return None
    secs = [(float(a), float(b), k) for a, b, k in secs]
    if (secs[0][0] != -180.0 or secs[-1][1] != 180.0 or any(s[0] >= s[1] for s in secs)
            or any(p[1] != q[0] for p, q in zip(secs, secs[1:]))
            or any(s[2] not in ("stepped", "smooth") for s in secs)):
        raise SystemExit("dome \"sectors\": [from, to, \"stepped\" | \"smooth\"] in order from -180 to 180")
    half = float(shape.get("blend_deg", 6.0)) / 2.0
    edges = []                                  # (azimuth, weight below it, weight above it)
    for p, q in zip(secs, secs[1:] + secs[:1]):
        if p[2] != q[2]:
            edges.append((p[1] if p[1] < 180.0 else -180.0, float(p[2] == "smooth"), float(q[2] == "smooth")))
    marks = sorted(e[0] for e in edges)
    if any((b - a) % 360.0 < 2.0 * half for a, b in zip(marks, marks[1:] + marks[:1])) and len(marks) > 1:
        raise SystemExit("dome \"sectors\": a sector narrower than its blends (\"blend_deg\")")

    def weight(az):
        d = (math.degrees(az) + 180.0) % 360.0 - 180.0
        for e, w0, w1 in edges:
            x = (d - e + 180.0) % 360.0 - 180.0
            if abs(x) < half:
                t = (x + half) / (2.0 * half)
                return w0 + (w1 - w0) * t * t * (3.0 - 2.0 * t)
        return next(float(k == "smooth") for a, b, k in secs if d < b or b == 180.0)
    return weight


def dome_walls(shape, height):
    """The room's walls: (distance function az (radians, the panorama's frame) -> metres, the
    corners drawn as clean folds [(az, r high side, r low side)]).
      * stepped (no "shape"): straight walls in plan between the ground line's points, with an exact
        vertical step at each building corner (ground_steps);
      * "shape": "smooth": one smooth closed curve (smooth_outline; "smooth_deg" the window, default
        40, "min_m" the nearest wall, default 12), no corners;
      * "sectors" (a hybrid, sector_weight): stepped walls in the stepped sectors, the smooth curve in
        the smooth ones, blended where they meet; corners only where the walls are wholly stepped."""
    max_m = float(shape.get("max_m", 100.0))
    outline = ground_outline(shape["ground_line"], height, max_m)
    smooth = None
    if shape.get("shape") == "smooth" or shape.get("sectors"):
        smooth = smooth_outline(outline, float(shape.get("smooth_deg", 40.0)), float(shape.get("min_m", 12.0)))
    if shape.get("shape") == "smooth":
        return smooth, []
    weight = sector_weight(shape)
    steps = ground_steps(shape["ground_line"], height, max_m)
    if weight is not None:
        for a, r_hi, r_lo in steps:
            if 0.0 < weight(a) < 1.0:
                raise SystemExit(f"dome \"sectors\": the corner at {math.degrees(a):+.1f} lies in a blend; "
                                 "move the sector's border")
        steps = [s for s in steps if weight(s[0]) == 0.0]
    sharp = outline
    if steps:   # the outline with exact vertical steps
        pts = [p for p in outline if not any(abs((p[0] - s[0] + math.pi) % (2 * math.pi) - math.pi)
                                             <= math.radians(STEP_MAX_DEG) / 2 + 1e-9 for s in steps)]
        for a, r_hi, r_lo in steps:
            for aa, rr in ((a - 1e-4, r_lo), (a + 1e-4, r_hi)):
                pts.append((aa, rr * math.sin(aa), rr * math.cos(aa)))
        sharp = sorted(pts)
    if weight is None:
        return (lambda az: outline_distance(sharp, az)), steps

    def wall(az):
        w = weight(az)
        if w >= 1.0:
            return smooth(az)
        r = outline_distance(sharp, az)
        return r if w <= 0.0 else r + w * (smooth(az) - r)
    return wall, steps


def wall_distance(shape, height):
    """The room's wall distance function az (radians) -> metres (dome_walls)."""
    return dome_walls(shape, height)[0]


def spaced(e0, e1, n, density, steps=400):
    """n + 1 elevations from e0 to e1 (radians), evenly spaced in the integral of density(e): rows
    dense where linear interpolation inside a triangle misplaces the texture most."""
    es = [e0 + (e1 - e0) * i / steps for i in range(steps + 1)]
    cum = [0.0]
    for i in range(steps):
        cum.append(cum[-1] + 0.5 * (density(es[i]) + density(es[i + 1])) * abs(es[i + 1] - es[i]))
    out, j = [], 0
    for k in range(n + 1):
        target = cum[-1] * k / n
        while j < steps - 1 and cum[j + 1] < target:
            j += 1
        span = cum[j + 1] - cum[j]
        f = 0.0 if span <= 0 else (target - cum[j]) / span
        out.append(es[j] + (es[j + 1] - es[j]) * min(max(f, 0.0), 1.0))
    out[0], out[-1] = e0, e1
    return out


def object_extent(obj, az, height, wall_r):
    """A freestanding object at azimuth az (radians, the panorama's frame): (distance of its foot,
    foot elevation, top elevation) or None. `obj`: "az" [from, to], "foot" [elevation at from, at
    to] (where it meets the ground: a straight line in plan between the two), "top" [elevation of
    its silhouette's top at from, at to] (degrees). It must stand in front of the wall."""
    a0, a1 = (math.radians(a) for a in obj["az"])
    off = (az - a0 + 1e-9) % (2 * math.pi) - 1e-9
    if not -1e-9 <= off <= (a1 - a0) % (2 * math.pi) + 1e-9:
        return None
    seg = ground_outline([[obj["az"][0], obj["foot"][0]], [obj["az"][1], obj["foot"][1]]], height, 1e4)
    d = outline_distance(seg, az)
    if d >= 0.98 * wall_r:
        return None
    f = min(max(off / max((a1 - a0) % (2 * math.pi), 1e-9), 0.0), 1.0)
    top = math.radians(obj["top"][0] + (obj["top"][1] - obj["top"][0]) * f)
    foot = -math.atan2(height, d)
    return (d, foot, top) if top > foot else None


def shaped_dome(shape, height, front, u0, columns=DOME_COLUMNS, err_texels=DOME_ERR_TEXELS):
    """The room's dome: (vertices [(x, y, z, u, v)] in the game's dome space, triangle strips
    [[index, ...]], facts). `shape` is the room's "dome" entry: "ground_line" [[azimuth, elevation]]
    in degrees (the panorama's direction right of its first view, where the ground meets the
    buildings), "objects" (freestanding things near the camera, object_extent), "ceiling_m" (the
    flat sky's height above the floor), "max_m" (the farthest wall).

    A column per texture-aligned azimuth (u = 1 - k / columns; the dome's yaw Y = 360 (U0 - u), the
    panorama's direction front - Y as dome_texture puts it), each with the same rings: the floor
    from the nadir to the foot of the wall (or of an object: a vertical "standee" from its foot to
    its top, so it stands instead of lying on the floor), the wall to the ceiling, the ceiling to the
    zenith. The rings of each part sit at the same elevations in every column (clamped to the
    column's own foot and top, where they collapse into degenerate triangles), so neighbouring
    columns make square-ish quads. Linear interpolation of the texture inside a triangle misplaces
    it by about d^2 tan(t) / 4 for rows d apart on a plane seen at t from its normal (the floor:
    t = 90 - |elevation|), so the rings are spaced for `err_texels` along a column.

    The walls are dome_walls': stepped (the default), with a clean fold at each building corner;
    "shape": "smooth", one smooth closed curve with no standees and no clone patches - the objects
    lie on the floor and walls as the photo projects them; or "sectors", a hybrid of the two (the
    walls only: every object stands, in front of whichever wall is behind it)."""
    h = height
    ceil_y = float(shape.get("ceiling_m", 45.0))
    smooth = shape.get("shape") == "smooth"
    wall, steps = dome_walls(shape, h)
    objects = [] if smooth else shape.get("objects", [])      # smooth: no standees, no clone patches
    half_pi = math.pi / 2

    def floor_density(e):                        # floor: t = 90 - |e|
        return 1.0 / math.sqrt(max(math.tan(min(-e, half_pi - 1e-6)), 1e-9)) if e < 0 else 1e3

    def wall_density(e):                         # wall: t = |e|
        return math.sqrt(abs(math.tan(max(min(e, half_pi - 1e-3), -half_pi + 1e-3))))

    def ceiling_density(e):                      # ceiling: t = 90 - e
        return math.sqrt(1.0 / max(math.tan(max(e, 1e-3)), 1e-6))

    def rows(e0, e1, dens, err_t):
        """Ring elevations from e0 to e1, the misplacement err_t texels at most along a column."""
        step = 2.0 * math.sqrt(err_t * math.pi / 2048)   # d = step / density
        s, n = 0.0, 400
        for i in range(n):
            a, b = e0 + (e1 - e0) * i / n, e0 + (e1 - e0) * (i + 1) / n
            s += 0.5 * (dens(a) + dens(b)) * abs(b - a)
        return spaced(e0, e1, max(1, math.ceil(s / step)), dens)

    # A building corner (a near wall ending against a far one, dome_walls' steps) is a clean radial
    # fold at its azimuth: four columns there - the high-azimuth side's wall (its own texture), the
    # same place with the far side's texture, the low side's wall with the far side's texture, and
    # with its own - so the near wall keeps its corner pixels up to the edge and the connecting face
    # (edge-on from the centre, seen from the menus' cameras beside it) carries the far side's
    # column instead of a slice stretched across the edge.
    eps = math.radians(STEP_TEXTURE_DEG)

    def column(u, az, r):
        return (u, math.radians(front) - az, az, r, -math.atan2(h, r), math.atan2(ceil_y - h, r))

    def u_at(az):
        return (u0 - (math.radians(front) - az) / (2 * math.pi)) % 1.0

    cols = []
    for k in range(columns + 1):
        u = 1.0 - k / columns
        az = math.radians(front) - 2 * math.pi * (u0 - u)
        prev = cols[-1][2] if cols else az + 1.0
        for a, r_hi, r_lo in sorted(steps, reverse=True):     # the dome's column order: azimuth falling
            while a > prev:
                a -= 2 * math.pi
            if az < a < prev:
                u_far = u_at(a + eps) if r_hi > r_lo else u_at(a - eps)
                for uu, rr in ((u_at(a + eps), r_hi), (u_far, r_hi), (u_far, r_lo), (u_at(a - eps), r_lo)):
                    cols.append(column(uu, a, rr))
        cols.append(column(u, az, wall(az)))
    columns = len(cols) - 1
    floor_e = rows(-half_pi, max(c[4] for c in cols), floor_density, err_texels)
    wall_e = rows(min(c[4] for c in cols), max(c[5] for c in cols), wall_density, err_texels)
    ceil_e = rows(min(c[5] for c in cols), half_pi, ceiling_density, err_texels)
    n_f, n_w, n_c = len(floor_e) - 1, len(wall_e) - 1, len(ceil_e) - 1
    rings = n_f + n_w + n_c + 1
    verts = []
    for u, yaw, az, r, e_b, e_t in cols:
        sy, cy = math.sin(yaw), math.cos(yaw)
        es = ([min(e, e_b) for e in floor_e[:-1]] + [e_b] + [min(max(e, e_b), e_t) for e in wall_e[1:-1]]
              + [e_t] + [max(e, e_t) for e in ceil_e[1:]])
        for i, e in enumerate(es):
            if i <= n_f:                                        # the floor
                d = 0.0 if i == 0 else (r if i == n_f else h / math.tan(-e))
                p = (d * sy, 0.0, d * cy)
            elif i <= n_f + n_w:                                # the wall
                p = (r * sy, ceil_y if i == n_f + n_w else h + r * math.tan(e), r * cy)
            else:                                               # the ceiling
                d = 0.0 if i == rings - 1 else (ceil_y - h) / math.tan(e)
                p = (d * sy, ceil_y, d * cy)
            verts.append((p[0], p[1], p[2], u, 0.5 - e / math.pi))
    # strips, one per ring pair; the Hangar's winding: (p1 - p0) x (p2 - p0) of a strip's even
    # triangles (odd ones swapped) points into the dome (PA_SU_SC_MODE_CNTL culls back faces).
    # First a strip of two indices, which draws nothing. It was a workaround, no longer
    # needed (dome_rmb left out the index block's u32 index size, so the game read the indices 4
    # bytes late); kept, as it is harmless.
    strips = [[0, 0]]
    for j in range(rings - 1):
        s = []
        for k in range(columns + 1):
            s += [k * rings + j, k * rings + j + 1]
        strips.append(s)
    # Freestanding things near the camera (benches, planters, lamp posts: "objects"): a vertical
    # "standee" each, in front of the floor, from its foot to its top, its edges exactly at the
    # object's own azimuths. From the panorama's centre it covers the object's picture behind it;
    # from the menus' cameras the object stands instead of lying flat.
    def to_dome(a, r, y):                                   # the panorama's frame -> the dome's space
        yaw = math.radians(front) - a
        return (r * math.sin(yaw), y, r * math.cos(yaw))

    def uv_of(a, el):                                       # a direction (panorama frame) -> (u, v)
        return (u0 - (math.radians(front) - a) / (2 * math.pi)) % 1.0, 0.5 - el / math.pi

    clone_strips = []

    def outline_object(o):
        """A thing with an irregular silhouette standing on another (a closed parasol in its planter):
        "outline" [[elevation, azimuth from, azimuth to], ...] bottom to top (degrees, read on the
        panorama), "foot" [elevation] where its support meets the ground (its distance). The standee
        follows the silhouette - a rectangle would carry the background beside it as a standing
        slice - and the wall it hides from the centre is covered with the facade beside it
        ("clone_wall" [degrees round, metres up]; default: its widest width + 1 degree, "side")."""
        d = h / math.tan(math.radians(-o["foot"][0]))
        rows_ = [(math.radians(e), math.radians(a_lo), math.radians(a_hi)) for e, a_lo, a_hi in o["outline"]]
        n = len(rows_) - 1
        for edge in (2, 1):                                 # the dome's column order: azimuth falling
            for row in rows_:
                a, e = row[edge], row[0]
                verts.append(to_dome(a, d, h + d * math.tan(e)) + uv_of(a, e))
        grid(n, 2)
        widest = max(r[2] - r[1] for r in rows_)
        d_az, d_y = o.get("clone_wall") or (o.get("side", 1) * (math.degrees(widest) + 1.0), 0.0)
        # the wall patch a little wider than the silhouette's outline (OUTLINE_MARGIN_DEG), in
        # columns at most 0.5 degrees apart: a wider face would cut through a curved wall (a smooth
        # sector's, its blends) and leave the object's picture showing through
        m = math.radians(OUTLINE_MARGIN_DEG)
        wrows = [(e + (m if i == n else 0.0), lo - m, hi + m) for i, (e, lo, hi) in enumerate(rows_)]
        n_wc = max(1, math.ceil(math.degrees(widest + 2 * m) / 0.5))
        us = []
        for c in range(n_wc + 1):                           # from the high-azimuth edge
            for e, lo, hi in wrows:
                a = hi + (lo - hi) * c / n_wc
                r = wall(a)
                if r <= d:
                    raise SystemExit(f"dome object {o['outline'][0]}: not in front of the wall")
                y = h + r * math.tan(e)
                a_s = a + math.radians(d_az)
                uv = uv_of(a_s, math.atan2(y + d_y - h, wall(a_s)))
                us.append(uv[0])
                verts.append(to_dome(a, r - 0.01, y) + uv)
        unwrap(us)
        grid(n, n_wc + 1, True)
        return {"az": [round(math.degrees(min(r[1] for r in rows_)), 1), round(math.degrees(max(r[2] for r in rows_)), 1)],
                "kind": "outline", "clone": None, "clone_wall": [round(d_az, 2), round(d_y, 2)]}

    def grid(rows_of, n_cols, clone=False):
        """Strips over a patch whose vertices were appended column by column, rows_of + 1 each."""
        base = len(verts) - n_cols * (rows_of + 1)
        for j in range(rows_of):
            s = []
            for c in range(n_cols):
                s += [base + c * (rows_of + 1) + j, base + c * (rows_of + 1) + j + 1]
            if clone:
                clone_strips.append(len(strips))
            strips.append(s)

    def unwrap(us):                                         # a patch never crosses the texture's seam
        if max(us) - min(us) > 0.5:
            raise SystemExit("a dome object's clone crosses the texture's seam (u 0/1); move it")
        return us

    clones = []
    for o in objects:
        if "outline" in o:
            clones.append(outline_object(o))
            continue
        post = o.get("kind") == "post"
        a0, a1 = (math.radians(a) for a in o["az"])
        span = (a1 - a0) % (2 * math.pi)
        inner = sorted({(c[2] - a0) % (2 * math.pi) for c in cols[:-1] if 0 < (c[2] - a0) % (2 * math.pi) < span})
        azs = [a0 + f for f in [0.0] + ([] if post else inner) + [span]]
        ext = []
        for a in azs:
            r = wall(a)
            hit = object_extent(o, a, h, r)
            if hit is None:
                raise SystemExit(f"dome object {o['az']}: not in front of the wall at {math.degrees(a):.1f}")
            ext.append((a, r, -math.atan2(h, r)) + hit)       # a, wall R, wall foot, d, foot, top
        ext.reverse()               # the dome's column order (its yaw rising): the Hangar's winding

        def bottom(a, foot):
            """The standee's lower edge: its foot, or "bottom" [elevation at from, at to] for a thing
            standing on another (a parasol in its planter)."""
            if "bottom" not in o:
                return foot
            f = min(max(((a - a0) % (2 * math.pi)) / max(span, 1e-9), 0.0), 1.0)
            return max(foot, math.radians(o["bottom"][0] + (o["bottom"][1] - o["bottom"][0]) * f))

        n_o = max(2, len(rows(min(bottom(x[0], x[4]) for x in ext), max(x[5] for x in ext), wall_density,
                              err_texels)) - 1)
        for a, r, e_b, d, foot, top in ext:
            lo = bottom(a, foot)
            for j in range(n_o + 1):
                e = lo + (top - lo) * j / n_o
                verts.append(to_dome(a, d, h + d * math.tan(e)) + uv_of(a, e))
        grid(n_o, len(ext))
        # What the standee hides from the centre still holds the object's picture: on the floor
        # behind it, and on the wall behind its top. Seen from the menus' cameras beside it, that
        # picture lies flat. Patches 1 cm in front of
        # the floor and the wall cover it, textured from visible paving / facade nearby: the floor
        # moved by a translation on the ground (direction and scale kept; "clone" [dx, dz] m in the
        # panorama's frame, x = r sin(az), z = r cos(az); default: inward past the object for
        # blocks, sideways for posts), the wall by [degrees round, metres up] ("clone_wall";
        # default: just above for blocks, beside for posts).
        am = a0 + span / 2
        depth = max(min(r, h / math.tan(-top) if top < 0 else r) - d for a, r, e_b, d, foot, top in ext)
        width = max(r for a, r, e_b, d, foot, top in ext) * span
        if "clone" in o:
            tx, tz = o["clone"]
        elif post:
            side = o.get("side", 1)
            tx, tz = side * (width + 0.3) * math.cos(am), -side * (width + 0.3) * math.sin(am)
        else:
            tx, tz = -(depth + 0.3) * math.sin(am), -(depth + 0.3) * math.cos(am)
        # The floor patch's own columns: no wider than ~0.9 degrees as its source (nearer the centre,
        # where the same width spans more of the panorama) is seen; rings along each column spaced
        # evenly in the source's floor density (its elevation as seen from the centre).
        def source_az(a, t):
            return math.atan2(t * math.sin(a) + tx, t * math.cos(a) + tz)

        s_span = abs((source_az(ext[0][0], ext[0][3]) - source_az(ext[-1][0], ext[-1][3]) + math.pi)
                     % (2 * math.pi) - math.pi)
        n_pc = max(len(ext) - 1, math.ceil(math.degrees(s_span) / 0.9))
        fext = []
        for i in range(n_pc + 1):
            a = a1 - span * i / n_pc                      # the dome's column order
            r = wall(a)
            fext.append((a, r, None) + object_extent(o, a, h, r))
        n_r = 10
        us = []
        if "bottom" in o:           # standing on something: nothing of the floor is hidden behind it
            fext = []
        for a, r, e_b, d, foot, top in fext:
            r_end = min(r, h / math.tan(-top)) if top < 0 else r
            ts = [(d - 0.02) + (r_end - d + 0.02) * i / 200 for i in range(201)]
            el_s = [-math.atan2(h, math.hypot(t * math.sin(a) + tx, t * math.cos(a) + tz)) for t in ts]
            cum = [0.0]
            for i in range(200):
                cum.append(cum[-1] + floor_density(min(el_s[i], -1e-3)) * abs(el_s[i + 1] - el_s[i]) + 1e-9)
            k = 0
            for j in range(n_r + 1):
                target = cum[-1] * j / n_r
                while k < 199 and cum[k + 1] < target:
                    k += 1
                f = (target - cum[k]) / max(cum[k + 1] - cum[k], 1e-12)
                rr = ts[k] + (ts[k + 1] - ts[k]) * min(max(f, 0.0), 1.0)
                sx, sz = rr * math.sin(a) + tx, rr * math.cos(a) + tz
                uv = uv_of(math.atan2(sx, sz), -math.atan2(h, math.hypot(sx, sz)))
                us.append(uv[0])
                verts.append(to_dome(a, rr, 0.01) + uv)
        if fext:
            unwrap(us)
            grid(n_r, len(fext), True)
        wall_h = [r * (math.tan(top) - math.tan(e_b)) for a, r, e_b, d, foot, top in ext]
        if max(wall_h) > 0.0:
            d_az, d_y = o.get("clone_wall") or ((o.get("side", 1) * (math.degrees(span) + 1.0), 0.0) if post
                                                 else (0.0, max(wall_h) + 0.1))
            n_wp = max(2, len(rows(min(max(x[2], bottom(x[0], x[4])) for x in ext), max(x[5] for x in ext),
                                   wall_density, err_texels)) - 1)
            us = []
            for a, r, e_b, d, foot, top in ext:
                lo_y = max(0.0, h + r * math.tan(bottom(a, foot))) if "bottom" in o else 0.0
                hi_y = max(lo_y, h + r * math.tan(top))
                a_s = a + math.radians(d_az)
                r_s = wall(a_s)
                for j in range(n_wp + 1):
                    y = lo_y + (hi_y - lo_y) * j / n_wp
                    uv = uv_of(a_s, math.atan2(y + d_y - h, r_s))
                    us.append(uv[0])
                    verts.append(to_dome(a, r - 0.01, y) + uv)
            unwrap(us)
            grid(n_wp, len(ext), True)
        else:
            d_az = d_y = None
        clones.append({"az": o["az"], "kind": o.get("kind", "block"), "clone": [round(tx, 3), round(tz, 3)],
                       "clone_wall": None if d_az is None else [round(d_az, 2), round(d_y, 2)]})
    facts = {"columns": columns, "rings": rings, "floor_rings": n_f, "wall_rings": n_w, "ceiling_rings": n_c,
             "nearest_m": min(c[3] for c in cols), "farthest_m": max(c[3] for c in cols), "ceiling_m": ceil_y,
             "objects": len(objects), "clones": clones, "clone_strips": clone_strips}
    return verts, strips, facts


def room_dome(room, height, front, u0):
    """shaped_dome for a room's "dome" entry ("columns" / "err_texels" override the defaults)."""
    shape = room["dome"]
    return shaped_dome(shape, height, front, u0, columns=int(shape.get("columns", DOME_COLUMNS)),
                       err_texels=float(shape.get("err_texels", DOME_ERR_TEXELS)))


def strip_triangles(strips):
    for s in strips:
        for t in range(len(s) - 2):
            yield (s[t], s[t + 1], s[t + 2]) if t % 2 == 0 else (s[t], s[t + 2], s[t + 1])


def dome_check(verts, strips, height, u0, samples=4, skip=()):
    """Facts on a dome mesh as the GPU draws it: triangles facing out of the dome (culled: holes),
    and, per triangle, how far the texture lands from the right place inside it (the GPU
    interpolates (u, v) linearly across the triangle): the angle between the direction the
    interpolated (u, v) names and the direction of the interpolated point seen from
    (0, height, 0), at most over a grid of `samples` steps an edge, in texels of the 4096-wide
    panorama (0.088 degrees). Strips in `skip` (the clone patches, textured from elsewhere on
    purpose) count for the facing only."""
    outward = degenerate = 0
    errs = []
    texel = 2 * math.pi / 4096
    skip = set(skip)
    tris = [(t, i in skip) for i, s in enumerate(strips) for t in strip_triangles([s])]
    for (a, b, c), facing_only in tris:
        pa, pb, pc = verts[a], verts[b], verts[c]
        e1 = [pb[i] - pa[i] for i in range(3)]
        e2 = [pc[i] - pa[i] for i in range(3)]
        n = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        if math.sqrt(sum(x * x for x in n)) < 1e-9:
            degenerate += 1
            continue
        ctr = [(pa[i] + pb[i] + pc[i]) / 3 for i in range(3)]
        to_c = (-ctr[0], height - ctr[1], -ctr[2])
        cos = (n[0] * to_c[0] + n[1] * to_c[1] + n[2] * to_c[2]) / (
            math.sqrt(sum(x * x for x in n)) * max(math.sqrt(sum(x * x for x in to_c)), 1e-9))
        if cos < -1e-3:            # (corner folds are edge-on from the centre: cos 0)
            outward += 1
        if facing_only:
            continue
        worst = 0.0
        for i in range(samples + 1):
            for j in range(samples + 1 - i):
                wa, wb = i / samples, j / samples
                wc = 1.0 - wa - wb
                dx, dy, dz = (wa * pa[m] + wb * pb[m] + wc * pc[m] for m in range(3))
                dy -= height
                ln = math.sqrt(dx * dx + dy * dy + dz * dz)
                if ln < 1e-9:
                    continue
                el = math.asin(max(-1.0, min(1.0, dy / ln)))
                ya = math.atan2(dx, dz)
                u = wa * pa[3] + wb * pb[3] + wc * pc[3]
                v = wa * pa[4] + wb * pb[4] + wc * pc[4]
                yi = 2 * math.pi * (u0 - u)              # the dome's yaw the texture shows there
                ei = math.pi * (0.5 - v)
                dyaw = (yi - ya + math.pi) % (2 * math.pi) - math.pi
                hav = (math.sin((ei - el) / 2) ** 2 + math.cos(ei) * math.cos(el) * math.sin(dyaw / 2) ** 2)
                worst = max(worst, 2 * math.asin(min(1.0, math.sqrt(hav))) / texel)
        errs.append(worst)
    return {"outward": outward, "degenerate": degenerate, "triangles": len(tris), "errors": errs}


def dome_index_block(data, name):
    """(offset, index count) of a dome object's index block (u32 3, u32 count, u32 index size 2, the
    u16 indices), 16 u32 after the sub-mesh's name, which follows the vertices' u32 1, 1, 1, 2."""
    first, count = dome_vertices(data, name)
    at = first + 16 * count + 16                     # u32 1, 1, 1, 2
    nlen = struct.unpack_from(">I", data, at)[0]
    at += 4 + nlen + 16 * 4
    kind, n, size = struct.unpack_from(">III", data, at)
    if kind != 3 or size != 2:
        raise SystemExit(f"{name}: no 16-bit index block where the Hangar's is")
    return at, n


def dome_rmb(data, name, verts, strips):
    """The template's .rmb.bin (the Hangar's) with its dome object's mesh replaced [V
    10.10: The Hangar's and The Warehouse's domes, 1476 / 1687 vertices and 3963 / 4759 indices,
    differ only in these places]:
      * the world bounding box (header +0x04 min, +0x14 max) and the object's centre / half-extent
        box (+0x7C: centre, -half, +half, each x y z 0);
      * the vertex block (u32 count before it; float3 position + u16 u, v, stride 16);
      * the index block (u32 3, u32 count, u32 index size 2, then the u16 indices: triangle strips,
        0xFFFF restarts), 16 u32 after the sub-mesh's name, which follows the vertices' u32 1, 1, 1,
        2 [V: in the F10 capture 4731 the GPU reads the Hangar's dome indices from right after the
        size field, as carbin.py's index buffers];
      * five precompiled command buffers after it (the draw passes): each a vertex fetch constant
        (0xFFFFFFFF, then its size in dwords << 2 | endian) and a DRAW_INDX packet (0, count << 16 |
        6 = triangle strip, 0xFFFFFFFF, 0x40000000 | count)."""
    first, count = dome_vertices(data, name)
    vend = first + 16 * count
    at, n_old = dome_index_block(data, name)
    tail = data[at + 12 + 2 * n_old:]
    indices = []
    for s in strips:
        if indices:
            indices.append(0xFFFF)
        indices += s
    nv, ni = len(verts), len(indices)
    if nv > DOME_VTX_LIMIT or ni > DOME_IDX_LIMIT:
        raise SystemExit(f"dome mesh too big: {nv} vertices, {ni} indices (limits {DOME_VTX_LIMIT} / "
                         f"{DOME_IDX_LIMIT}); fewer \"columns\" in the room's \"dome\" entry")
    tail = bytearray(tail)
    fetch_hits = []
    p = tail.find(b"\xff\xff\xff\xff")
    while p >= 0:
        if p + 8 <= len(tail):
            d1 = struct.unpack_from(">I", tail, p + 4)[0]
            if (d1 >> 2) & 0xFFFFFF == count * 4 and d1 & 3 == 2:
                fetch_hits.append(p + 4)
        p = tail.find(b"\xff\xff\xff\xff", p + 1)
    draw = struct.pack(">4I", 0, (n_old << 16) | 6, 0xFFFFFFFF, 0x40000000 | n_old)
    draw_hits = []
    p = tail.find(draw)
    while p >= 0:
        draw_hits.append(p)
        p = tail.find(draw, p + 1)
    if len(fetch_hits) != 5 or len(draw_hits) != 5:
        raise SystemExit(f"{name}: {len(fetch_hits)} vertex fetches / {len(draw_hits)} draws, the Hangar has 5 / 5")
    for q in fetch_hits:
        d1 = struct.unpack_from(">I", tail, q)[0]
        struct.pack_into(">I", tail, q, (d1 & ~(0xFFFFFF << 2)) | ((nv * 4) << 2))
    for q in draw_hits:
        struct.pack_into(">4I", tail, q, 0, (ni << 16) | 6, 0xFFFFFFFF, 0x40000000 | ni)
    lo = [min(v[i] for v in verts) for i in range(3)]
    hi = [max(v[i] for v in verts) for i in range(3)]
    ctr = [(lo[i] + hi[i]) / 2 for i in range(3)]
    half = [(hi[i] - lo[i]) / 2 for i in range(3)]
    out = bytearray(data[:first - 8])
    struct.pack_into(">4f4f", out, 0x04, *lo, 0.0, *hi, 0.0)
    struct.pack_into(">12f", out, 0x7C, *ctr, 0.0, *(-x for x in half), 0.0, *half, 0.0)
    out += struct.pack(">II", nv, 16)
    for x, y, z, u, v in verts:
        out += struct.pack(">3f2H", x, y, z, min(65535, max(0, int(round(u * 65535)))),
                           min(65535, max(0, int(round(v * 65535)))))
    out += data[vend:at] + struct.pack(">III", 3, ni, 2) + struct.pack(f">{ni}H", *indices) + tail
    return bytes(out), (lo, hi)


def pvs_bounds(data, lo, hi):
    """The visibility file's box for its one model [V: The Hangar's and The Warehouse's .pvs hold
    their dome's oriented box at +0x1E1: three axis rows (x y z 0), the centre (x y z 1), the half
    extents (x y z 0), matching their vertices' extents along those axes]: axis-aligned here."""
    out = bytearray(data)
    ctr = [(lo[i] + hi[i]) / 2 for i in range(3)]
    half = [(hi[i] - lo[i]) / 2 for i in range(3)]
    struct.pack_into(">20f", out, 0x1E1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, *ctr, 1.0, *half, 0.0)
    return bytes(out)


# -- the texture ---------------------------------------------------------------------------------------
def logluv_row(rgbe_row, cols):
    """LogLuv bytes of the pixels cols[] (indices into an RGBE row)."""
    m00, m01, m02 = M[0]
    m10, m11, m12 = M[1]
    m20, m21, m22 = M[2]
    out = bytearray(4 * len(cols))
    log2 = math.log2
    ldexp = math.ldexp
    cache = {}
    k = 0
    for c in cols:
        key = rgbe_row[4 * c:4 * c + 4]
        hit = cache.get(key)
        if hit is None:
            e = key[3]
            if e:
                f = ldexp(1.0, e - 136)
                r, g, b = (key[0] + 0.5) * f, (key[1] + 0.5) * f, (key[2] + 0.5) * f
            else:
                r = g = b = 0.0
            r, g, b = max(r, 1e-6), max(g, 1e-6), max(b, 1e-6)
            xp = r * m00 + g * m10 + b * m20
            y = r * m01 + g * m11 + b * m21
            s = r * m02 + g * m12 + b * m22
            le = min(max(2.0 * log2(y) + 127.0, 0.0), 255.996)
            hi = int(le)
            lo = int(round((le - hi) * 255.0))
            if lo > 255:
                hi, lo = hi + 1, 0
            hit = bytes((min(255, round(xp / s * 255)), min(255, round(y / s * 255)), hi, lo))
            cache[key] = hit
        out[k:k + 4] = hit
        k += 4
    return out


def dome_texture(pano_path, u0, front_yaw):
    """The panorama (viewer layout: the first view at the centre column, turning right to the right,
    the zenith on top) as the dome's linear LogLuv texture. Texel column u sits on the dome at yaw
    360 (U0 - u) (its vertices' atan2(x, z)); in the menus that yaw DEcreases to the right of the
    screen (seen in game with a calibration pattern), so a texel at dome yaw Y
    shows the panorama's direction front_yaw - Y (relative to its first view)."""
    w, h, rows = read_hdr_rgbe(pano_path)
    cols = []
    for u in range(w):
        rel = (front_yaw / 360.0) - (u0 - (u + 0.5) / w)   # the panorama's direction, in turns
        cols.append(int(((rel + 0.5) % 1.0) * w) % w)
    lin = bytearray()
    for y in range(h):
        lin += logluv_row(rows[y], cols)
    return w, h, lin


# -- the picture on HOMESPACE SELECT -------------------------------------------------------------------
def select_picture(pano_path, info, hfov=100.0, pitch=-4.0, yaw=0.0):
    """880 x 313 RGBA: the panorama's first view (turned `yaw` degrees right: the room's facing), as
    the game's tone map showed it there (its exposure and filmic curve, from the capture; without
    the grading LUT)."""
    w, h, rows = read_hdr_rgbe(pano_path)
    tm = info.get("hable") or {"A": 0.6, "B": 0.04, "CB": 0.0252, "DF": 0.0308, "DE": 0.00066,
                               "EF": 0.0214286, "fW": 0.911577}
    e = info.get("exposure", 1.24)
    t = math.tan(math.radians(hfov) / 2.0)
    p = math.radians(pitch)
    cp, sp = math.cos(p), math.sin(p)
    px = bytearray()

    def tone(x):
        x *= e
        y = ((x * (tm["A"] * x + tm["CB"]) + tm["DE"]) / (x * (tm["A"] * x + tm["B"]) + tm["DF"]) - tm["EF"]) / tm["fW"]
        return int(math.sqrt(min(max(y, 0.0), 1.0)) * 255.0 + 0.5)

    for j in range(ART_H):
        yv = (1.0 - 2.0 * (j + 0.5) / ART_H) * t * ART_H / ART_W
        for i in range(ART_W):
            xv = (2.0 * (i + 0.5) / ART_W - 1.0) * t
            # camera space (x right, y up, z forward), pitched
            dx, dy, dz = xv, yv * cp + sp, -yv * sp + cp
            az = math.atan2(dx, dz) + math.radians(yaw)
            el = math.atan2(dy, math.hypot(dx, dz))
            sx = ((az / (2 * math.pi) + 0.5) % 1.0) * w
            sy = (0.5 - el / math.pi) * h
            x0, y0 = int(sx) % w, min(max(int(sy), 0), h - 1)
            q = rows[y0][4 * x0:4 * x0 + 4]
            r, g, b = rgbe_float(*q)
            px += bytes((tone(r), tone(g), tone(b), 255))
    return bytes(px)


# -- TrackSettings.xml ----------------------------------------------------------------------------------
def track_settings(room, info, front):
    """Mountain Pass's outdoor homespace settings with the source track's tone curve, grading,
    bloom and shadow colour, the capture's exposure, and the sun turned with the panorama: the dome
    then shows the scenery as the race showed it, and the car's shadow falls as the scenery's do."""
    import re
    text = (MEDIA / "tracks" / SETTINGS_TEMPLATE / "TrackSettings.xml").read_text(encoding="latin-1")
    src_env = room.get("source", {}).get("environment")
    src = None
    if src_env:
        f = MEDIA / "tracks" / src_env / "TrackSettings.xml"
        if f.is_file():
            src = f.read_text(encoding="latin-1")

    def element(xml, tag):
        m = re.search(rf"<{tag}\b[^>]*/>", xml)
        return m.group(0) if m else None

    if src:
        for tag in ("filmicTone", "DesaturateAmount", "DesatLuminosity", "DesatPostMod", "bloomCutoff",
                    "bloomScale", "bloomWeights", "ShadowColor", "LightColor"):
            new = element(src, tag)
            old = element(text, tag)
            if new and old:
                text = text.replace(old, new)
        sun = re.search(r'<ShadowLightDirection x="([^"]+)" y="([^"]+)" z="([^"]+)"/>', src)
        if sun and "yaw_deg" in info:
            # The sun's direction (the light travels along this vector) as the dome shows the
            # panorama: the sun's yaw in the track relative to the first view, then where
            # dome_texture puts that direction on the dome (dome yaw = front - relative yaw).
            x, y, z = (float(v) for v in sun.groups())
            flat = math.hypot(x, z)
            rel = math.degrees(math.atan2(-x, -z)) - float(info["yaw_deg"])
            dome = math.radians(front - rel)
            nx, nz = -math.sin(dome) * flat, -math.cos(dome) * flat
            text = re.sub(r'<ShadowLightDirection [^>]*/>',
                          f'<ShadowLightDirection x="{nx:.6f}" y="{y:.6f}" z="{nz:.6f}"/>', text)
    elif room.get("sun") or info.get("sun"):
        # An outside panorama (panorama.py import): the light from the brightest part of its sky
        # (azimuth right of the first view, elevation), turned onto the dome as above. A room's
        # own "sun" (same fields) overrides it: a modelled room whose key light is known (its
        # softboxes overhead, where the panorama's brightest part is a flat near the horizon).
        sun = room.get("sun") or info["sun"]
        el = math.radians(float(sun["el_deg"]))
        dome = math.radians(front - float(sun["az_deg"]))
        nx, nz = -math.sin(dome) * math.cos(el), -math.cos(dome) * math.cos(el)
        text = re.sub(r'<ShadowLightDirection [^>]*/>',
                      f'<ShadowLightDirection x="{nx:.6f}" y="{-math.sin(el):.6f}" z="{nz:.6f}"/>', text)
    # The exposure the race applied at the first view (its adaptive part included); the homespace's
    # own adaptation stays off (all Exp_ 0, as Mountain Pass's).
    stops = info.get("exposure_stops")
    if stops is not None:
        text = re.sub(r'(<filmicTone\b[^>]*exposure=")[^"]*(")', rf"\g<1>{stops:.6f}\g<2>", text)
    gain = room.get("brightness", 1.0)
    if gain != 1.0:
        text = re.sub(r'(<filmicTone\b[^>]*exposure=")([^"]*)(")',
                      lambda m: f'{m.group(1)}{float(m.group(2)) + math.log2(gain):.6f}{m.group(3)}', text)
    # The dome's multiplier (Mountain Pass 1.3; TopGear Studio 1.0). A room made for the local
    # viewer, which shows the panorama at the exposure alone, sets 1.0 to look as it does there.
    if room.get("sky_scale") is not None:
        text = re.sub(r'(<skyScale value=")[^"]*(")', rf'\g<1>{float(room["sky_scale"]):.6f}\g<2>', text)
    # "dynamic_cubemap": false - the car reflects the room's staticcarcubemap.xpr (TopGear Studio's way)
    if room.get("dynamic_cubemap") is False:
        text = text.replace('DynamicCubemap="1"', 'DynamicCubemap="0"')
    # the car's own light (it lights only the car): "ibl_ambient_scale" (the spherical-harmonics ambient, Mountain Pass
    # 1.7, the Hangar 2.0, TopGear Studio 3.0) and "ibl_direct_scale" (the key light along ShadowLightDirection, 0.5 /
    # 0.65 / 0.575); the studio 3.0 / 0.5, so a white car reads white beside the room's baked whites (key 0.75 was
    # too bright in game)
    for key, attr in (("ibl_ambient_scale", "iblAmbientScale"), ("ibl_direct_scale", "iblDirectScale")):
        if room.get(key) is not None:
            text, n = re.subn(rf'(<imageBasedLighting\b[^>]*\b{attr}=")[^"]*(")', rf'\g<1>{float(room[key]):.6f}\g<2>', text)
            if n != 1:
                raise SystemExit(f"{room['key']}: TrackSettings has no imageBasedLighting {attr}")
    # the bloom: "bloom_cutoff" (the exposed luminance a pixel must pass to bloom, Mountain
    # Pass 1.3, TopGear Studio 2.099) and "bloom_scale" (its strength, 2.528 / 2.585); the studio cutoff 1.5. The
    # pattern needs the space after the tag, so bloomCutoffScale is left alone.
    for key, tag in (("bloom_cutoff", "bloomCutoff"), ("bloom_scale", "bloomScale")):
        if room.get(key) is not None:
            text, n = re.subn(rf'(<{tag}\s+value=")[^"]*(")', rf'\g<1>{float(room[key]):.6f}\g<2>', text)
            if n != 1:
                raise SystemExit(f"{room['key']}: TrackSettings has no single {tag}")
    return text.encode("latin-1")


# -- the rows -----------------------------------------------------------------------------------------
TRACK_COLS72 = TRACK_COLS


def rooms_sql(reg):
    pack = reg["pack"]
    offer_id = int(pack["package"], 16)
    lines = [f"-- FM4ever: the mod's homespaces ({len(reg['rooms'])}). Rows cloned from Mountain Pass (track "
             f"{TRACK_TEMPLATE}, environment {ENV_TEMPLATE}); names in the shared strings pack.",
             "-- A new environment must be known content: an offer of this package (PubOfferingID = its "
             ".puboffer, LicenseMask 0) and a ContentType 3 mapping (run 6).",
             f"INSERT OR REPLACE INTO ContentOffers (ID, OfferId, DisplayName, Description, PubOfferingID, "
             f"LicenseLevel, LicenseMask, IsDLC, ImagePath, ThumbPath, IsInstalled, IsPurchased, IsVIP, Hidden, "
             f"IsALaCarte, SeasonPassOffer) VALUES ('{pack['package'].upper()}', {offer_id}, '', '', "
             f"{pack['offer']}, 2, 0, 1, '', '', 0, 0, 0, 1, 0, 0);"]
    for k, room in enumerate(reg["rooms"]):
        e, t, folder, art = room["env_id"], room["track_id"], room["folder"], room["art"]
        lg = f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Home_Space_LG\\{art}_1.tga"
        s = {n: string_id(tab, n) for tab, items in room_strings(room).items() for n, _ in items}
        lines.append(f"-- {room['key']}: {room['name']}")
        lines.append(
            f"INSERT OR REPLACE INTO Environments (Id, Location, ImagePath, MediaName, DisplayName, "
            f"ShortDisplayName, ThumbImageName, Description, CountryId, ShowOnMap, MapX, MapY) SELECT {e}, "
            f"'{s[f'IDS_Location_{e}']}', '{lg}', '{folder}', '{s[f'IDS_DisplayName_{e}']}', "
            f"'{s[f'IDS_ShortDisplayName_{e}']}', '{art}', '{s[f'IDS_Description_{e}']}', CountryId, 0, 0.0, 0.0 "
            f"FROM Environments WHERE Id={ENV_TEMPLATE};")
        cols = TRACK_COLS72.replace("id, DisplayName, ShortDisplayName, MediaName",
                                    f"{t}, '{s[f'IDS_DisplayName_{t}']}', '{s[f'IDS_ShortDisplayName_{t}']}', "
                                    f"'{folder}'").replace("Logo, LogoSmall", f"'{lg}', LogoSmall").replace(
            # "homespace_select": false keeps a room off CHANGE HOMESPACE (Tracks.IsHomespace 0): a room the game loads by
            # its folder name only
            "IsHomespace", "1" if room.get("homespace_select", True) else "0").replace("EnvironmentId", str(e))
        lines.append(f"INSERT OR REPLACE INTO Tracks ({TRACK_COLS72}) SELECT {cols} FROM Tracks WHERE id={TRACK_TEMPLATE};")
        # the mapping's row id: offer * 10 + k for the shared pack; a room's own pack names its own base
        # ("mapping_base"), clear of the shared pack's ids (offer 4721: 47210-47221 for twelve rooms)
        lines.append(f"INSERT OR REPLACE INTO ContentOffersMapping (Id, OfferId, ContentId, ContentType) VALUES "
                     f"({int(pack.get('mapping_base', pack['offer'] * 10)) + k}, {offer_id}, {e}, 3);")
    return "\n".join(lines) + "\n"


# -- commands -------------------------------------------------------------------------------------------
def cmd_room(args):
    import json
    reg = load_rooms()
    rooms = reg["rooms"]
    if args.action == "list":
        for r in rooms:
            print(f"{r['key']:20} {r['folder']} track {r['track_id']} env {r['env_id']} art {r['art']}: "
                  f"{r['name']!r} / {r['short']!r} - {r['description']!r}\n{'':21}{r['pano']}")
        return 0
    if args.action == "remove":
        reg["rooms"] = [r for r in rooms if r["key"] != args.key]
        save_rooms(reg)
        print(f"removed {args.key}; {len(reg['rooms'])} room(s) left")
        return 0
    old = next((r for r in rooms if r["key"] == args.key), None)
    if old is None:
        used = {r["slot"] for r in rooms}
        nn = next(n for n in FREE_SLOTS if n not in used)
        # a new room stays out of shipped files until the player calls it finished (room_released)
        room = {"key": args.key, **slot_ids(nn), "released": False}
        rooms.append(room)
    else:
        room = old
    pano = Path(args.pano).resolve()
    room["pano"] = pano.relative_to(ROOT).as_posix() if ROOT in pano.parents else str(pano)
    for k in ("name", "short", "description", "location"):
        v = getattr(args, k)
        if v is not None:
            room[k] = v
    for k in ("name", "short", "description"):
        if not room.get(k):
            raise SystemExit(f"--{k} is needed")
    if args.brightness is not None:
        room["brightness"] = args.brightness
    if args.facing is not None:
        room["facing_deg"] = args.facing
    info_path = pano.with_suffix(".json")
    if info_path.is_file():
        info = json.loads(info_path.read_text())
        tid = info.get("track_id")
        if tid is not None:   # Laguna Seca is track 0
            room["source"] = {"track_id": tid, "environment": track_row(tid)["MediaName"],
                              "yaw_deg": info.get("yaw_deg"), "eye": info.get("eye"),
                              "exposure_stops": info.get("exposure_stops")}
        elif isinstance(info.get("source"), dict):   # an outside panorama: credit, licence
            room["source"] = dict(info["source"], front_deg=info.get("front_deg"),
                                  height=info.get("height"), gain=info.get("gain"))
    save_rooms(reg)
    print(f"{'updated' if old else 'added'} {room['key']}: {room['folder']} (track {room['track_id']}, "
          f"environment {room['env_id']}, art {room['art']})")
    return 0


def build_room(room, reg, dz, main_files, log):
    import json
    folder, lo = room["folder"], room["folder"].lower()
    pano = ROOT / room["pano"]
    info_path = pano.with_suffix(".json")
    info = json.loads(info_path.read_text()) if info_path.is_file() else {}
    z = fzip.FZip(MEDIA / "tracks" / DOME_TEMPLATE / "bin.zip")
    names = [i.filename for i in z.infos()]
    rmb_name = next(n for n in names if n.endswith(".rmb.bin"))
    tex_name = max((n for n in names if n.startswith("_0x") and n.endswith(".bin")),
                   key=lambda n: z.find(n).file_size)
    rmb = z.read(rmb_name)
    u0 = dome_u0(rmb, DOME_OBJECT)
    height = float(room.get("height") or info.get("height") or 1.1)
    # The room's facing: the panorama's direction (degrees right of its first view, the F10's)
    # the menus' default view looks at behind the car - 0 unless turned (room add --facing).
    facing = float(room.get("facing_deg", 0.0))
    front = MENU_VIEW_YAW + facing
    src = MEDIA / "tracks" / DOME_TEMPLATE
    tl = DOME_TEMPLATE.lower()
    pvs = (src / "Ribbon_00" / f"{tl}_00.pvs").read_bytes()
    if room.get("dome"):
        # a dome in the room's own shape: its mesh in the Hangar's dome object, the
        # visibility file's box widened to it
        verts, strips, facts = room_dome(room, height, front, u0)
        rmb, (box_lo, box_hi) = dome_rmb(rmb, DOME_OBJECT, verts, strips)
        pvs = pvs_bounds(pvs, box_lo, box_hi)
        log(f"  {room['key']}: its own dome, {len(verts)} vertices, {sum(len(s) + 1 for s in strips) - 1} "
            f"indices ({facts['columns']} columns x {facts['rings']} rings, {facts['objects']} objects with "
            f"cloned floor behind them); walls "
            f"{facts['nearest_m']:.1f}-{facts['farthest_m']:.1f} m, ceiling {facts['ceiling_m']:.0f} m")
    else:
        rmb = dome_reproject(rmb, DOME_OBJECT, height)
    head, fw, w, h, _ = caff_texture(z.read(tex_name))
    pw, ph, lin = dome_texture(pano, u0, front)
    if (pw, ph) != (w, h):
        raise SystemExit(f"{pano}: {pw}x{ph}, the dome's texture is {w}x{h}")
    raw = bytearray(w * h * 4)
    xds.tile_into(raw, lin, w, h, w, 4)
    tex = head + bytes(xds.endian_swap(raw, (fw >> 6) & 3))
    ents = []
    for n in names:
        if n.endswith(("build_report.html", "buildNumber.txt", "VersionData.xml")):
            continue
        data = tex if n == tex_name else rmb if n == rmb_name else z.read(n)
        ents.append((n, data))
        if n.startswith(DOME_TEMPLATE):
            ents.append((folder + n[len(DOME_TEMPLATE):], data))
    fzip.write_zip(dz / f"{folder}_pri_65.zip", ents)
    main_files += [
        (f"media/Tracks/{folder}/TrackSettings.xml", track_settings(room, info, front)),
        (f"media/Tracks/{folder}/Ribbon_00/{lo}_00.pvs", pvs),
        (f"media/Tracks/{folder}/Ribbon_00/{lo}_track_00.crowd", (src / "Ribbon_00" / f"{tl}_track_00.crowd").read_bytes()),
        (f"media/Tracks/{folder}/Ribbon_00/collobjs.xml", (src / "Ribbon_00" / "collobjs.xml").read_bytes())]
    # the picture on HOMESPACE SELECT, from the template's (format, size)
    tz = fzip.FZip(MEDIA / "UI" / "Textures.zip")
    tmpl = xds.Xds(tz.read(ART_TEMPLATE), "art")
    art = tmpl.encode_rgba(ART_W, ART_H, select_picture(room_select_pano(room), info, yaw=facing))
    main_files.append((f"media/UI/Textures/UI4/Logos/Home_Space_LG/{room['art']}_1.xds", art))
    return u0, height


def cmd_build(args):
    reg = load_rooms()
    rooms = [r for r in reg["rooms"] if not args.rooms or r["key"] in args.rooms.split(",")]
    if not rooms:
        raise SystemExit("no rooms (homespace.py room add ...)")
    floors = [r["key"] for r in rooms if r.get("floor")]
    if floors and not FLOOR_BUILDER and not getattr(args, "ignore_floor", False):
        # A room with a "floor" block is built on Mountain Pass's archive by homespace_floor.py
        # (numpy), which runs this build with its own room step. Building it here would
        # quietly give the room without its floor.
        raise SystemExit(f"{', '.join(floors)}: a \"floor\" block - build with "
                         "python scripts\\homespace\\homespace_floor.py build [--rooms ...] "
                         "(or --ignore-floor for the Hangar's dome without the floor)")
    for pack, group in pack_groups(reg, rooms):
        build_pack(reg, pack, group)
    return 0


def build_pack(reg, pack, rooms):
    """One content package of `rooms` (all of them in `pack`)."""
    pkg = PACK72_OUT / "pack" / pack["package"]
    if pkg.exists():
        shutil.rmtree(pkg)
    dz = pkg / "Media" / "DLCZips"
    loose = dz / f"{pack['offer']}_pri_65"
    (loose / "media" / "db" / "patch").mkdir(parents=True)
    (pkg / "Media" / f"{pack['offer']}.puboffer").write_bytes(b" \r\n")
    sub = dict(reg, rooms=rooms, pack=pack)
    sql = rooms_sql(sub)
    (loose / "media" / "db" / "patch" / f"{pack['offer'] * 1000 + 999}_execute.sql").write_bytes(sql.encode("utf-8"))
    db, _ = hzcar_db.merged_db(FM4_DB, hzcar_db.default_fm4_patches())
    db.executescript(sql)
    print("CHANGE HOMESPACE rows with the pack:", [r[0] for r in db.execute(LIST_QUERY)])
    main_files = []
    mounts = []
    for room in rooms:
        u0, height = build_room(room, reg, dz, main_files, print)
        mounts.append(room["folder"])
        folder, lo = room["folder"], room["folder"].lower()
        tl = DOME_TEMPLATE.lower()
        src = MEDIA / "tracks" / DOME_TEMPLATE
        col = loose / "media" / "Tracks" / folder / "Ribbon_00"
        col.mkdir(parents=True)
        shutil.copy(src / "Ribbon_00" / f"{tl}_track_00.col", col / f"{lo}_track_00.col")
        ai_src, ai = MEDIA / "AI" / "Tracks", loose / "media" / "AI" / "Tracks"
        ai.mkdir(parents=True, exist_ok=True)
        for ext in (".geo", ".irt", ".seg"):
            f = next(p for p in ai_src.iterdir() if p.name.lower() == f"{tl}_00{ext}")
            shutil.copy(f, ai / f"{folder}_00{ext}")
        for lv in ("Level1", "Level2", "Level3"):
            (ai / lv).mkdir(exist_ok=True)
            f = next(p for p in (ai_src / lv).iterdir() if p.name.lower() == f"{tl}_00.bin")
            shutil.copy(f, ai / lv / f"{lo}_00.bin")
        seg = ai / "SegmentProfiles" / f"{lo}_00"
        seg.mkdir(parents=True)
        shutil.copy(ai_src / "SegmentProfiles" / f"{tl}_00" / "default.bin", seg / "default.bin")
        facing = float(room.get("facing_deg", 0.0))
        dome = "its own dome" if room.get("dome") else f"dome from {DOME_TEMPLATE} re-projected"
        print(f"  {room['key']}: {folder} (track {room['track_id']}, env {room['env_id']}), {dome} "
              f"from {height:.2f} m (U0 {u0:.4f}), the panorama's "
              f"{facing:+.0f} degrees at dome yaw {MENU_VIEW_YAW:.1f} (the menus' default view)")
    fzip.write_zip(dz / f"{pack['offer']}_pri_65.zip", main_files)
    (dz / "zipmount.xml").write_bytes(
        ('<zipmount>\r\n' + "".join(
            f'   <zip Name="{m}_pri_65.zip" Mount="game:\\Media\\Tracks\\{m}\\bin\\" '
            f'AltRootPath="game:\\Media\\Tracks\\{m}\\bin\\" ShouldCache="0" />\r\n' for m in mounts)
         + '</zipmount>\r\n').encode("ascii"))
    (PACK72_OUT / "pack" / f"{pack['package']}.header").write_bytes(
        content_header(pack["package"], pack["display"], 1))
    total = sum(p.stat().st_size for p in pkg.rglob("*") if p.is_file())
    print(f"pack: {pkg} ({total / 1048576:.1f} MB); the names: hzstrings.py build (the shared strings pack)")
    return 0


def cmd_dome(args):
    """A room's own dome: the walls' distances, the mesh's size and how far the texture
    lands from the right place inside its triangles - without building."""
    import json
    room = next((r for r in load_rooms()["rooms"] if r["key"] == args.key), None)
    if room is None or not room.get("dome"):
        raise SystemExit(f"{args.key}: no such room, or it has no \"dome\" entry (homespaces.json)")
    pano = ROOT / room["pano"]
    info = json.loads(pano.with_suffix(".json").read_text()) if pano.with_suffix(".json").is_file() else {}
    z = fzip.FZip(MEDIA / "tracks" / DOME_TEMPLATE / "bin.zip")
    rmb = z.read(next(i.filename for i in z.infos() if i.filename.endswith(".rmb.bin")))
    u0 = dome_u0(rmb, DOME_OBJECT)
    height = float(room.get("height") or info.get("height") or 1.1)
    front = MENU_VIEW_YAW + float(room.get("facing_deg", 0.0))
    verts, strips, facts = room_dome(room, height, front, u0)
    shape = room["dome"]
    wall = wall_distance(shape, height)
    kind = "hybrid" if shape.get("sectors") else shape.get("shape", "stepped")
    print(f"{room['key']}: the {kind} walls from the panorama's centre ({height} m above "
          "the floor), every 15 degrees right of its first view:")
    print("  " + "  ".join(f"{a:+d}: {wall(math.radians(a)):.1f}" for a in range(-180, 180, 15)))
    if shape.get("sectors"):
        print("  sectors: " + ", ".join(f"{a:+g}..{b:+g} {k}" for a, b, k in shape["sectors"])
              + f"; blended over {float(shape.get('blend_deg', 6.0)):g} degrees at each border")
    n_idx = sum(len(s) + 1 for s in strips) - 1
    clones = facts.pop("clones")
    skip = facts.pop("clone_strips")
    print(f"  {len(verts)} vertices, {n_idx} indices (limit {DOME_IDX_LIMIT}), {facts}")
    for c in clones:
        print(f"  object {c['az']} ({c['kind']}): floor behind it cloned from {c['clone']} m away, wall from "
              f"{c['clone_wall']} (degrees round, metres up)")
    chk = dome_check(verts, strips, height, u0, skip=skip)
    e = sorted(chk["errors"])
    print(f"  {chk['triangles']} triangles ({chk['triangles'] - len(e) - chk['degenerate']} in clone patches), "
          f"{chk['degenerate']} degenerate, {chk['outward']} facing out; texture misplacement inside a "
          f"triangle (texels, 0.088 degrees): median {e[len(e) // 2]:.2f}, 99% {e[int(len(e) * 0.99)]:.2f}, "
          f"max {e[-1]:.1f}; over 1 texel: {sum(x > 1 for x in e)} triangles (the steps between near and far "
          f"walls and their corners)")
    longest = 0.0                                            # the longest edge of a drawn triangle
    for t in strip_triangles(strips):
        pa, pb, pc = (verts[i] for i in t)
        if pa[:3] == pb[:3] or pb[:3] == pc[:3] or pa[:3] == pc[:3]:
            continue
        longest = max(longest, *(math.dist(p[:3], q[:3]) for p, q in ((pa, pb), (pb, pc), (pc, pa))))
    print(f"  longest triangle edge {longest:.1f} m; nearest wall {facts['nearest_m']:.2f} m, "
          f"farthest {facts['farthest_m']:.2f} m")
    # the index block as written into the Hangar's file (u32 3, count, index size 2, indices)
    out, _ = dome_rmb(rmb, DOME_OBJECT, verts, strips)
    at, n = dome_index_block(out, DOME_OBJECT)
    want = []
    for s in strips:
        if want:
            want.append(0xFFFF)
        want += s
    got = list(struct.unpack_from(f">{n}H", out, at + 12))
    print(f"  index block: 3, {n}, 2, then {'the strips exactly' if got == want else 'NOT the strips'}; "
          f"{len(out)} bytes")
    return 0 if got == want else 1


def cmd_install72(args):
    guard(args.root, getattr(args, "allow_player_profile", False))
    reg = load_rooms()
    # --rooms: the packages those rooms are built into (a room with its own pack); else the shared one
    keys = getattr(args, "rooms", None)
    if keys:
        rooms = [r for r in reg["rooms"] if r["key"] in keys.split(",")]
        if len(rooms) != len(set(keys.split(","))):
            raise SystemExit(f"--rooms {keys}: not every key is a registered room")
        packages = [p["package"] for p, _ in pack_groups(reg, rooms)]
    else:
        packages = [reg["pack"]["package"]]
    for package in packages:
        install_package72(args, package)
    return 0


def install_package72(args, package):
    dst, hdr = content_paths(args.root, package)
    if args.action == "install":
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(PACK72_OUT / "pack" / package, dst)
        hdr.parent.mkdir(parents=True, exist_ok=True)
        hdr.write_bytes((PACK72_OUT / "pack" / f"{package}.header").read_bytes())
        print(f"installed {dst}")
    else:
        if dst.exists():
            shutil.rmtree(dst)
        if hdr.exists():
            hdr.unlink()
        print(f"removed {dst}")
    return 0


def cmd_pano_calib(args):
    """A calibration panorama (viewer layout): twelve 30-degree colour bands round the horizon, hue
    rising to the right, a white post at the first view (yaw 0), a black one at +90, a thin white
    one at -90; a grey checkerboard floor. In game it shows which way the menu looks and whether
    the dome mirrors."""
    w, h = 4096, 2048

    def hsv(hh, s, v):
        i, f = int(hh * 6) % 6, hh * 6 - int(hh * 6)
        p, q, t = v * (1 - s), v * (1 - f * s), v * (1 - (1 - f) * s)
        return [(v, t, p), (q, v, p), (p, v, t), (p, q, v), (t, p, v), (v, p, q)][i]

    def col(az):
        return int(round((az + 180.0) / 360.0 * w))

    rows = []
    for y in range(h):
        el = 90.0 - (y + 0.5) / h * 180.0
        row = bytearray(4 * w)
        if el >= 0:
            if el < 20:
                for b in range(12):
                    row[4 * col(b * 30 - 180):4 * col(b * 30 - 150)] = rgbe_bytes(*hsv(b / 12.0, 0.85, 0.9)) * (
                        col(b * 30 - 150) - col(b * 30 - 180))
            else:
                row[:] = rgbe_bytes(0.5 + el / 180, 0.5 + el / 180, 0.55 + el / 180) * w
            if el < 30:
                for az, half, c in ((0, 1.5, (8.0, 8.0, 8.0)), (90, 1.5, (0.0, 0.0, 0.0)), (-90, 0.4, (8.0, 8.0, 8.0))):
                    a, b = col(az - half), col(az + half)
                    row[4 * a:4 * b] = rgbe_bytes(*c) * (b - a)
        else:
            k0 = int(-el / 6)
            for s in range(36):
                c = (0.4, 0.4, 0.4) if (s + k0) % 2 else (0.15, 0.15, 0.15)
                a, b = col(s * 10 - 180), col(s * 10 - 170)
                row[4 * a:4 * b] = rgbe_bytes(*c) * (b - a)
        rows.append(bytes(row))
    write_hdr_rows(args.out, w, rows)
    import json
    Path(args.out).with_suffix(".json").write_text(json.dumps(
        {"layout": "viewer", "yaw_deg": 0.0, "exposure": 1.0, "exposure_stops": 0.0, "calibration": True}))
    print(f"{args.out}: calibration panorama {w}x{h}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list")
    p = sub.add_parser("pano-export")
    p.add_argument("source")
    p.add_argument("out")
    p.add_argument("--step", type=int, default=4)
    p = sub.add_parser("pano-test")
    p.add_argument("out")
    p.add_argument("--template", default=SRC)
    p = sub.add_parser("testpack")
    p.add_argument("action", choices=("build", "install", "uninstall"))
    p.add_argument("root", nargs="?")
    p.add_argument("--pano")
    p = sub.add_parser("race")
    p.add_argument("action", choices=("install", "uninstall"))
    p.add_argument("root")
    p.add_argument("track", type=int, nargs="?")
    p.add_argument("--at", help="x,y,z: start the player's car near this spot")
    p.add_argument("--behind", type=float, default=25.0)
    p = sub.add_parser("spots")
    p.add_argument("track", type=int)
    p.add_argument("--count", type=int, default=10)
    p.add_argument("--start", type=float, default=0.0, help="the first spot, as a fraction of the lap")
    p.add_argument("--span", type=float, default=1.0, help="the fraction of the lap the spots cover")
    p.add_argument("--side", type=float, default=0.0)
    p.add_argument("--prefix", default="spot")
    p = sub.add_parser("room")
    p.add_argument("action", choices=("add", "remove", "list"))
    p.add_argument("key", nargs="?")
    p.add_argument("--pano")
    p.add_argument("--name")
    p.add_argument("--short")
    p.add_argument("--description")
    p.add_argument("--location")
    p.add_argument("--brightness", type=float)
    p.add_argument("--facing", type=float,
                   help="degrees right of the F10's direction the menus' default view looks at "
                        "(turns the room without a new capture; 0 = the F10's)")
    p = sub.add_parser("build")
    p.add_argument("--rooms", help="key,key,...: only these (default: every registered room)")
    p.add_argument("--ignore-floor", action="store_true",
                   help="build rooms with a \"floor\" block on the Hangar's dome, without the floor "
                        "(otherwise refused: scripts\\homespace\\homespace_floor.py build builds them)")
    p = sub.add_parser("pack")
    p.add_argument("action", choices=("install", "uninstall"))
    p.add_argument("root")
    p.add_argument("--allow-player-profile", action="store_true",
                   help="allow data\\user (the player's save), when the player asked for it; back up first")
    p.add_argument("--rooms", help="k1,k2: install the packages these rooms are built into (default: the shared pack)")
    p = sub.add_parser("dome")
    p.add_argument("key")
    p = sub.add_parser("pano-calib")
    p.add_argument("out")
    args = ap.parse_args()
    if args.cmd == "room":
        if args.action != "list" and not args.key:
            raise SystemExit("room add / remove need a key")
        if args.action == "add" and not args.pano:
            raise SystemExit("room add needs --pano")
        return cmd_room(args)
    if args.cmd == "build":
        return cmd_build(args)
    if args.cmd == "pack":
        return cmd_install72(args)
    if args.cmd == "dome":
        return cmd_dome(args)
    if args.cmd == "pano-calib":
        return cmd_pano_calib(args)
    if args.cmd == "race":
        if args.action == "install" and args.track is None:
            raise SystemExit("race install needs a track id")
        return cmd_race(args)
    if args.cmd == "spots":
        return cmd_spots(args)
    if args.cmd == "testpack":
        if args.action != "build" and not args.root:
            raise SystemExit("install / uninstall need a content root (a test profile)")
        return {"build": testpack_build, "install": testpack_install, "uninstall": testpack_uninstall}[args.action](args)
    return {"list": cmd_list, "pano-export": cmd_pano_export, "pano-test": cmd_pano_test}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
