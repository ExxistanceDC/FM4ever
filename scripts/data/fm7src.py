#!/usr/bin/env python3
"""Forza Motorsport 7 car zips as a source for fm23car.py: the reading that differs from FM2023's.

    python fm7src.py parts <car zip>                          each model file's parts (virtual part files)
    python fm7src.py materials <car zip> --fm7 <folder>        every material as the converter sees it

An FM7 car zip has FM2023's layout and containers (the same `Grub` model / texture bundles, chunk versions, the car
data file's per-file transforms read the same way), so fm23car.py builds it with three things swapped in here:

  * Part files.  FM7 packs several parts into one model file and merges a material's meshes across them: the left skirt's
    file holds both skirts in one mesh `skirtL_a_LOD0|skirtR_a_LOD0`, a door handle's file both front doors and handles,
    the steering column's file the steering wheel, a seat-belt file both seats.  `Reader.entries` yields one virtual
    file per part (the mesh name's part, `_label` pieces with their part), so FM2023's part map applies; a merged mesh
    whose parts map to different FM4 parts is split by side (left = -x, the car data file's left wheels).  A part the
    part map does not know stays with its file's own part (a head lamp's lens in the head lamp's file).
  * Materials.  FM7's base materials are another system (other shaders and parameter hashes; library folders such as
    exterior_glass, interior_plastic).  `Library.resolve` turns each into the FM2023 form the converter reads: an
    FM2023-style base path and shader for the family and the name rules, and the parameters it uses (tint, base / alpha /
    normal textures, glass tint, light channel, emissive colour, the paint's colour) under FM2023's hashes.  The table
    comes from comparing one car both games ship, material by material.
  * The library.  An FM7 `media` folder: media\\base\\cars\\_library\\materials.zip, media\\pcfamily\\cars\\_library\\
    textures.zip and media\\pcfamily\\_library\\textures.zip (the shared default maps).

Stdlib only; read-only on the game files.
"""
import argparse
import copy
import re
import sys
from collections import OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import modelbin                                  # noqa: E402

SUFFIX = re.compile(r"_LOD[S0-9]+$", re.I)


def library_zips(root):
    """The FM7 media folder's library zips: (materials, car textures, shared textures)."""
    m = Path(root) / "media"
    return (m / "base" / "cars" / "_library" / "materials.zip",
            m / "pcfamily" / "cars" / "_library" / "textures.zip",
            m / "pcfamily" / "_library" / "textures.zip")


def is_media_folder(root):
    """True when `root` holds an FM7-style media folder this module reads (the three library zips)."""
    return all(p.is_file() for p in library_zips(root))


# ----------------------------------------------------------------------------------------------
# Part files

def part_names(mesh_name):
    """The parts a mesh serves (its name split on '|', the _LOD suffix cut; `_label` pieces folded into their part)."""
    out = []
    for p in mesh_name.split("|"):
        if SUFFIX.search(p):
            n = SUFFIX.sub("", p).lower().replace("_label_", "_")
            if n.endswith("_label"):
                n = n[:-len("_label")]
            if n not in out:
                out.append(n)
    return out


def side_letter(a, b):
    """(letter of a, letter of b) where two part names differ only by an L / R swap, else None."""
    if len(a) != len(b):
        return None
    diff = [(x, y) for x, y in zip(a, b) if x != y]
    if len(diff) == 1 and set(diff[0]) == {"l", "r"}:
        return diff[0]
    return None


class View(modelbin.Model):
    """A model file's meshes of one virtual part: the file's buffers, its own mesh list; a mesh split by side keeps only the
    triangles of that side (`keep` on the mesh: a set of triangle indices)."""

    def __init__(self, md, meshes):
        self.__dict__.update(md.__dict__)
        self.meshes = meshes

    def _filter(self, gen, m):
        keep = m.get("keep")
        if gen is None or keep is None:
            return gen
        return (t for i, t in enumerate(gen) if i in keep)

    def triangles(self, m):
        return self._filter(super().triangles(m), m)

    def triangle_uvs(self, m, uvset):
        return self._filter(super().triangle_uvs(m, uvset), m)

    def triangle_morphs(self, m):
        return self._filter(super().triangle_morphs(m), m)


class Reader:
    """Virtual part files of an FM7 car zip (module doc).  part_of(base) -> the FM4 part a part file maps to (or None)."""

    def __init__(self, part_of):
        self.part_of = part_of
        self.real = {}                   # virtual part base -> the real file's base (AO maps follow the real file)
        self.split = []                  # report: merged meshes split by side

    def entries(self, path, patterns=("*.modelbin",)):
        for rel, data in modelbin.entries(path, patterns):
            low = rel.lower()
            if not low.endswith(".modelbin") or "_skeleton" in low or "/scene/proxylod" in low or "_library/" in low \
                    or not low.startswith("scene/"):
                yield rel, data
                continue
            yield from self.split_file(rel, modelbin.Model(data))

    def split_file(self, rel, md):
        folder, fname = rel.rsplit("/", 1)
        base = fname[:-len(".modelbin")].lower()
        groups = OrderedDict()

        def put(name, m):
            groups.setdefault(name, []).append(m)

        for m in md.meshes:
            names = part_names(m["name"])
            if not names:
                continue                 # shadow meshes
            # a part the part map does not know stays with the file's own part
            names = [n if self.part_of(n) is not None else base for n in names]
            uniq = list(OrderedDict.fromkeys(names))
            parts = {self.part_of(n) for n in uniq}
            if len(uniq) == 1 or len(parts) == 1:
                put(uniq[0], m)
                continue
            # parts that map to different FM4 parts: by side, when they are a left / right pair
            pair = side_letter(uniq[0], uniq[1]) if len(uniq) == 2 else None
            if pair is None:
                put(uniq[0], m)
                continue
            left = uniq[0] if pair[0] == "l" else uniq[1]
            right = uniq[1] if left == uniq[0] else uniq[0]
            lk, rk = set(), set()
            for i, t in enumerate(md.triangles(m)):
                (lk if sum(p[0] for p in t) < 0 else rk).add(i)
            for name, keep in ((left, lk), (right, rk)):
                if keep:
                    mm = dict(m)
                    mm["keep"] = keep
                    mm["tris"] = len(keep)
                    put(name, mm)
            self.split.append(f"{m['name']} -> {left} {len(lk)} / {right} {len(rk)} triangles")
        for name, meshes in groups.items():
            self.real[name] = base
            yield f"{folder}/{name}.modelbin", View(md, meshes)


# ----------------------------------------------------------------------------------------------
# Materials: FM7 base material -> the FM2023 form

# FM2023 parameter hashes the converter reads (fm23car.py / modelbin.py)
TINT = 0x53A946B6
BASE_TEX = 0x85E937A9
ALPHA_TEX = 0x698CA64F
NORMAL_TEX = 0xF9E8078D
GLASS_TINT = 0x1925D9BF
EMISSIVE_TINT = 0x1D6AA640
LIGHT_CHANNEL = 0x10B89985
EMISSIVE_TEX = 0x6161E552
PAINT_BASE, PAINT_FLAKE, PAINT_MIX = 0xC0CB2820, 0x38B56360, 0x604BA06B

# FM7's own [I: by value against FM2023's same car]
FM7_LIGHT_CHANNEL = (0x493073A0, 0x19416CFE)       # lbk_* lamps / lighting_* lamps and the gauges
FM7_EMISSIVE = (0x448306EA, 0xC308C931, 0x9BCED46E)  # lighting_* / lbk_* lamps' colour / a bulb glass's colour
FM7_LIGHT_MASK = 0x8F890E20                        # a lamp's light-mask picture (..._lightmasks_mask1)
FM7_PAINT = 0xC0CB2820                             # carpaint_standard's colour (linear)
# the tint by shader (FM7's colour parameter the FM2023 tint equals on the same car), then any of them
FM7_TINT_BY_SHADER = {
    "ch2diffnormglossalphaemissive": 0xEF5CCE09, "ch1diffnormglossalphaemissive": 0xF51639BE,
    "ext_simplemetal": 0x0E29312A, "int_ch2_simple_glossvar_001": 0x73A9E2DF,
    "int_ch2_simplenormalao_glossvar": 0x57C321A6, "simplediffuse": 0x57C321A6, "int_simplediffuse": 0x57C321A6,
    "int_ch1_normdiffuseopacity": 0xF51639BE, "int_ch1diffnormglossalpha": 0xF51639BE,
    "m_ch1normglossalphaemissive": 0x1F9B6488, "m_ch2normglossalphaemissive": 0x0E29312A,
    "rad_ch2_diffnorm": 0x2A257AE0, "int_ch1diffusemap": 0x938926B0,
}
FM7_TINTS = (0xEF5CCE09, 0xF51639BE, 0x73A9E2DF, 0x57C321A6, 0x1F3EB7A9, 0x1F9B6488, 0x2A257AE0, 0x938926B0, 0x0E29312A)

# FM7 library folder (+ name) -> FM2023 base under _fmnext, and an FM2023 shader name for fm23car.family_of
_RULES = [
    # (folder, name pattern, FM2023 base, FM2023 shader)
    ("carcolors", "", "carpaint_default\\carpaint", "car_automotive_paint"),
    ("*", "^carpaint", "carpaint_default\\carpaint", "car_automotive_paint"),
    ("wheelmaterials", "paint", "wheel\\wheelpaint", "car_automotive_paint"),
    ("wheelmaterials", "chrome", "metal\\chrome", "car_standard"),
    ("wheelmaterials", "", "metal\\aluminum", "car_standard"),
    ("specificuse", "^(backfacinggeo|blackglass|zeroblack)", "specialcase\\blackhole", "car_blackhole"),
    ("specificuse", "^frame", "specialcase\\blackframe", "car_standard"),
    ("specificuse", "^interior_lod", "specialcase\\interiorlod1", "car_interiorlod1"),
    ("specificuse", "^mirrorleft", "specialcase\\mirror_left", "car_mirror"),
    ("specificuse", "^mirrorright", "specialcase\\mirror_right", "car_mirror"),
    ("specificuse", "^mirror", "specialcase\\mirror_center", "car_mirror"),
    ("specificuse", "^undercarriage", "specialcase\\undercarriage_ch1", "car_standard"),
    ("specificuse", "^wheel_blur", "specialcase\\wheelblur_lip", "car_wheelblur"),
    ("specificuse", "^digitalgauge", "specialcase\\digitalscreen", "car_digitalscreen"),
    ("specificuse", "", "specialcase\\blackframe", "car_standard"),
    ("interior_misc", "^nav_screen", "specialcase\\digitalscreen", "car_digitalscreen"),
    ("interior_misc", "^int_gauges", "specialcase\\gaugeface_ch1", "car_standard_emissive"),
    ("interior_misc", "^gauge_needle", "specialcase\\gaugeneedle", "car_label"),
    ("interior_misc", "^defrost", "detail\\defrostlines_ch1", "car_label"),
    ("interior_misc", "^int_(symbols|doortags)", "label\\label_ch1", "car_label"),
    ("interior_misc", "^engine_low", "specialcase\\blackframe", "car_standard"),
    ("interior_misc", "embossed", "badge\\mfr_badge_ch1", "car_standard_coated"),
    ("*", "carbonfiber", "carbonfiber\\carbonfiber", "car_carbonfiber"),
    ("interior_misc", "", "plastic\\plastic", "car_standard"),
    ("exterior_glass", "^gls_window", "glass\\glass_window_side", "car_window"),
    ("exterior_glass", "^gls_windsh", "glass\\glass_windshield", "car_window"),
    ("exterior_glass", "", "glass\\glass", "car_glass"),
    ("exterior_litglass", "", "glass\\glass_detailed_ch1", "car_glass_detailed"),
    ("interior_glass", "^gls_window", "glass\\glass_window_side", "car_window"),
    ("interior_glass", "^gls_windsh", "glass\\glass_windshield", "car_window"),
    ("interior_glass", "", "glass\\glass", "car_glass"),
    ("radiosity", "glass", "glass\\glass", "car_glass"),
    ("radiosity", "metal", "metal\\chrome", "car_standard"),
    ("radiosity", "", "plastic\\plastic", "car_standard"),
    ("exterior_lights", "", "lamp\\emitter_ch1", "car_standard_emissive"),
    ("*", "chrome", "metal\\chrome", "car_standard"),
    ("exterior_metal", "^painted_metal_smooth", "paint\\paintedmetal", "car_standard"),
    ("exterior_metal", "(_ch1|custom)", "detail\\detail_metallic_ch1", "car_standard"),
    ("exterior_metal", "^painted", "plastic\\plastic", "car_standard"),
    ("exterior_metal", "", "metal\\aluminum", "car_standard"),
    ("interior_metal", "(alloptions|_ch1)", "label\\label_metallic_ch1", "car_label"),
    ("interior_metal", "", "metal\\aluminum", "car_standard"),
    ("exterior_misc", "^rubber", "rubber\\rubber", "car_standard"),
    ("exterior_misc", "^exhausthole", "specialcase\\blackframe", "car_standard"),
    ("exterior_misc", "", "plastic\\plastic", "car_standard"),
    ("*", "grille", "detail\\grille", "car_standard"),
    ("exterior_grilles", "", "detail\\grille", "car_standard"),
    ("interior_grilles", "", "detail\\grille", "car_standard"),
    ("exterior_plastic", "(_ch1|custom)", "detail\\detail_ch1", "car_standard"),
    ("exterior_plastic", "", "plastic\\plastic", "car_standard"),
    ("exterior_details", "", "detail\\detail_metallic_ch1", "car_standard"),
    ("interior_locks", "", "detail\\detail_metallic_ch1", "car_standard"),
    ("interior_screws", "", "detail\\screw_ch1", "car_standard"),
    ("screws", "", "detail\\screw_metallic_ch1", "car_standard"),
    ("interior_stitches", "", "detail\\stitch_ch1", "car_standard"),
    ("interior_leather", "embossed", "label\\label_ch1", "car_label"),
    ("interior_leather", "", "leather\\leather", "car_standard"),
    ("interior_fabric", "", "fabric\\cloth", "car_standard_fabric"),
    ("mfr_fabric", "", "label\\label_ch1", "car_label"),
    ("interior_plastic", "embossed", "detail\\detail_ch1", "car_standard"),
    ("interior_plastic", "seatbelt", "detail\\detail_ch1", "car_standard"),
    ("interior_plastic", "", "plastic\\plastic", "car_standard"),
    ("mfr_badges", "", "badge\\mfr_badge_ch1", "car_standard_coated"),
    ("mfr_emblems", "", "badge\\mfr_badge_ch1", "car_standard_coated"),
    ("brakes", "^rotor_edge", "brake\\rotoredge_ch1", "car_standard"),
    ("brakes", "^rotor", "brake\\brakerotor_ch1", "car_brakerotor"),
    ("brakes", "", "metal\\aluminum", "car_standard"),
    ("plates", "shadow", "plates\\plate_shadow", "car_nodraw"),
    ("plates", "", "plates\\plate", "licenseplate_atlas"),
    ("interior_donotuse", "glass", "glass\\glass", "car_glass"),
    ("interior_donotuse", "", "plastic\\plastic", "car_standard"),
    ("exterior_donotuse", "", "glass\\glass_detailed_ch1", "car_glass_detailed"),
]


def fm2023_form(base_path):
    """(FM2023-style base path, FM2023 shader path) for an FM7 base material path."""
    low = base_path.lower().replace("/", "\\")
    rest = low.split("\\materials\\", 1)[-1]
    folder, _, name = rest.rpartition("\\")
    folder = folder.rsplit("\\", 1)[-1]
    name = name[:-len(".materialbin")] if name.endswith(".materialbin") else name
    for f, pat, base, shader in _RULES:
        if (f == "*" or f == folder) and (not pat or re.search(pat, name)):
            return (f"Game:\\Media\\cars\\_library\\materials\\_fmnext\\{base}_fm7.materialbin",
                    f"Game:\\Media\\_library\\shaders\\{shader}\\{shader}.shaderbin")
    return (f"Game:\\Media\\cars\\_library\\materials\\_fmnext\\fm7\\{folder}\\{name}.materialbin",
            "Game:\\Media\\_library\\shaders\\car_standard\\car_standard.shaderbin")


def _textures(eff):
    return [(h, v[1]) for h, v in eff.items() if v[0] == 6 and isinstance(v[1], str)]


def _real(path):
    """False for FM7's default placeholder maps (defaultshader*, whitemask, flat grey).  FM7's stitch pictures sit in its
    `donotuse` folder too (interior_stitches\\stitch_009: stitch_009_diff / _opac): real, so fm23car.bake_tiles draws the
    seam's own stitches (left out, a door card's seam fell to FM4's coarse bump_stitching)."""
    p = path.lower()
    if re.search(r"\\donotuse\\swatches\\stitch_\d+_(diff|opac)_", p):
        return True
    return not any(k in p for k in ("default", "\\donotuse\\", "whitemask", "glossvariation", "\\genericmaps\\"))


def translate(shader, eff):
    """FM2023-form parameters {hash: (type, value)} from an FM7 material's effective parameters (base + overrides)."""
    out = {}
    sh = shader.lower().rsplit("\\", 1)[-1].replace(".shaderbin", "")
    paint = eff.get(FM7_PAINT)
    if "carpaint" in sh and paint and paint[0] in (0, 1):
        out[PAINT_BASE] = (1, paint[1])
        out[PAINT_FLAKE] = (1, paint[1])
        out[PAINT_MIX] = (2, 0.0)
    tint = FM7_TINT_BY_SHADER.get(sh)
    if tint is None or tint not in eff:
        tint = next((h for h in FM7_TINTS if h in eff and eff[h][0] in (0, 1)), None)
    if tint is not None and eff[tint][0] in (0, 1):
        out[TINT] = (1, eff[tint][1])
    tex = _textures(eff)
    diff = next((v for h, v in tex if re.search(r"_diff(_[0-9a-f]{8}-|\.swatchbin$)", v.lower()) and _real(v)), None)
    if diff:
        out[BASE_TEX] = (6, diff)
    alpha = next((v for h, v in tex if re.search(r"_(opac|alpha)(_[0-9a-f]{8}-|\.swatchbin$)", v.lower()) and _real(v)), None)
    if alpha:
        out[ALPHA_TEX] = (6, alpha)
    nrm = eff.get(NORMAL_TEX)
    if nrm and nrm[0] == 6 and _real(nrm[1]):
        out[NORMAL_TEX] = nrm
    if GLASS_TINT in eff:
        out[GLASS_TINT] = eff[GLASS_TINT]
    ch = next((eff[h] for h in FM7_LIGHT_CHANNEL if h in eff and eff[h][0] in (3, 4) and eff[h][1]), None)
    if ch:
        out[LIGHT_CHANNEL] = (4, ch[1])
    em = next((eff[h] for h in FM7_EMISSIVE if h in eff and eff[h][0] in (0, 1)), None)
    if em and ch:
        out[EMISSIVE_TINT] = (1, em[1])
    # a dial face's glowing picture (the car's own <media>_gauges_lite sheet beside its _gauges_diff)
    ge = next(((6, v) for h, v in tex if re.search(r"_gauges_lite(_[0-9a-f]{8}-|\.swatchbin$)", v.lower())), None)
    if ge and BASE_TEX in out:
        out[EMISSIVE_TEX] = ge
    if sh == "rotor":
        for h in (ROTOR_PATTERN, ROTOR_REPEATS):
            if h in eff:
                out[h] = eff[h]
    return out


# FM7's two-metal badge shader (badge_clc_2metaldiffuselerpch1: a maker's crest).  Its picture is three textures and a
# colour: the diffuse picture's colour over a metal (FM7_BADGE_METAL, the crest's gold field) where the picture's alpha is
# 0, the picture's own colour (lettering, stripes, the horse) where it is 1, and the badge's outline in the normal map's
# alpha (the picture's alpha is 1 in the corners: read as the cut-out, the wheel's crest drew in a black square and the
# bonnet crest as dark lettering on the car's paint).  Badge.picture composes the FM2023 form: one base picture, colour
# and alpha.  [I: by the textures; the second metal (0x9114636B, a dark grey) under the mask 0x04351B70 sits on the
# picture's black stripes and is left out]
BADGE_LERP_SHADER = "badge_clc_2metaldiffuselerpch1"
FM7_BADGE_METAL = 0xA4C801A3
# A metal drawn as a flat picture: its reflectance (linear) squared at this share, as a lit metal's colour reads darker and
# deeper than its reflectance.  0.6 puts the gold field (1.0, 0.766, 0.336) at sRGB (203, 160, 74), beside the painted gold
# of FM2023's own crest pictures (194, 144, 72) [I]
BADGE_METAL_DIFFUSE = 0.6


def _lin8(v):
    v /= 255.0
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def _srgb8(v):
    v = max(0.0, min(1.0, v))
    return round(255 * (v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055))


def badge_lerp_picture(diff, nrml, metal):
    """(w, h, RGBA bytes) of a two-metal badge (BADGE_LERP_SHADER) in the FM2023 form: the diffuse picture diff (w, h,
    RGBA) over the metal colour (linear) by the picture's alpha, the normal map nrml's alpha (any size) as the alpha."""
    w, h, px = diff
    nw, nh, npx = nrml
    lin = [_lin8(v) for v in range(256)]
    m = [BADGE_METAL_DIFFUSE * metal[k] * metal[k] for k in range(3)]
    memo = {}
    out = bytearray(w * h * 4)
    for y in range(h):
        ny = y * nh // h
        for x in range(w):
            o = (y * w + x) * 4
            key = px[o:o + 4]
            rgb = memo.get(key)
            if rgb is None:
                a = key[3] / 255.0
                rgb = memo[key] = bytes(_srgb8(m[k] * (1 - a) + lin[key[k]] * a) for k in range(3))
            out[o:o + 3] = rgb
            out[o + 3] = npx[(ny * nw + x * nw // w) * 4 + 3]
    return w, h, bytes(out)


# FM7's brake rotor shader draws the drilled holes procedurally: a small hole pattern (its gloss map, dark at the holes)
# repeated (u, v) times over the disc's polar UV set 3 (u round the disc, v across the friction ring).  Kept for the
# converter's drilled-disc picture (fm23car build_brakes, registry brake_discs)
ROTOR_PATTERN = 0x387E113D
ROTOR_REPEATS = 0xAD9F0D9F


def light_mask(eff):
    """True for a lamp whose functions come from a light-mask picture (FM7_LIGHT_MASK) with its channel left 0: a
    multi-function tail lamp (brake, turn and tail in one mesh)."""
    v = eff.get(FM7_LIGHT_MASK)
    return bool(v and v[0] == 6 and "lightmask" in v[1].lower())


def library_class():
    """fm23car.MaterialLib's FM7 form (imported late: fm23car imports this module)."""
    import fm23car
    from fzip import FZip

    class _Zips:
        """FZip.read over several zips: each info read from the zip it came from."""

        def __init__(self, zips):
            self.zips = zips
            self.owner = {}

        def add(self, z):
            out = {}
            for i in z.infos():
                self.owner[id(i)] = z
                out[i.filename.lower()] = i
            return out

        def read(self, info):
            return self.owner[id(info)].read(info)

        def close(self):
            for z in self.zips:
                z.close()

    class Library(fm23car.MaterialLib):
        """FM7's material and texture library (an FM7 `media` folder) and the car zip's own textures, giving materials in
        the FM2023 form (fm2023_form, translate)."""

        # fm23car.factory_colours' prefix for registry colours_extra paints: FM7's base materials ("carcolors\<name>")
        paint_library = "Game:\\Media\\cars\\_library\\materials\\"

        def __init__(self, root, car_zip):
            mz, tz, sz = (FZip(p) for p in library_zips(root))
            cz = FZip(car_zip)
            self.mz = mz
            self.minfo = {i.filename.lower(): i for i in mz.infos()}
            self.tz = _Zips([tz, sz, cz])
            self.tinfo = self.tz.add(tz)                 # the car textures: TexCache's "_library" lookups
            self.shared = self.tz.add(sz)
            self.car = self.tz.add(cz)
            self.bases, self.means = {}, {}
            self.raw = {}
            # game path (lower case) -> (w, h, RGBA): pictures composed here in the FM2023 form (badge_lerp_picture);
            # fm23car.TexCache reads them too
            self.virtual = {}

        def _picture(self, game_path):
            """(w, h, RGBA) of a texture at its top level, or None."""
            info = self._info(game_path)
            return modelbin.swatch_rgba(self.tz.read(info), 0) if info else None

        def _translate(self, shader, raw):
            """translate, with a two-metal badge's picture composed (badge_lerp_picture) as its base texture."""
            eff = translate(shader, raw)
            sh = shader.lower().rsplit("\\", 1)[-1].replace(".shaderbin", "")
            metal = raw.get(FM7_BADGE_METAL)
            nrml = raw.get(NORMAL_TEX)
            if sh == BADGE_LERP_SHADER and BASE_TEX in eff and metal and metal[0] in (0, 1) and nrml and nrml[0] == 6:
                diff = eff[BASE_TEX][1]
                stem = diff.lower().replace("/", "\\").rsplit("\\", 1)[-1].replace(".swatchbin", "")
                path = f"game:\\media\\cars\\_library\\textures\\fm7composed\\{stem}_badge.swatchbin"
                if path not in self.virtual:
                    d, n = self._picture(diff), self._picture(nrml[1])
                    self.virtual[path] = (badge_lerp_picture((d[0], d[1], bytes(d[2])), (n[0], n[1], bytes(n[2])),
                                                             metal[1][:3]) if d and n else None)
                if self.virtual[path] is not None:
                    eff[BASE_TEX] = (6, path)
                    eff[TINT] = (1, (1.0, 1.0, 1.0, 1.0))
                    eff.pop(ALPHA_TEX, None)
            return eff

        def close(self):
            self.mz.close()
            self.tz.close()

        def _info(self, game_path):
            low = game_path.lower()
            key = low.split("textures\\", 1)[-1].replace("\\", "/")
            if "\\cars\\_library\\" in low:
                return self.tinfo.get(key)
            if "\\media\\_library\\" in low:
                return self.shared.get(key)
            rest = low.split("\\cars\\", 1)[-1].partition("\\")[2].replace("\\", "/")
            return self.car.get(rest)

        def fm7_base(self, game_path):
            """(FM7 shader path, FM7 parameters) of a base material."""
            key = game_path.lower().split("materials\\", 1)[-1].replace("\\", "/")
            if key not in self.raw:
                info = self.minfo.get(key)
                if info:
                    self.raw[key] = modelbin.material_base(self.mz.read(info))
                else:
                    # a material only in the car zip's own Materials folder (a factory paint FM7 ships with the car but
                    # leaves out of its ManufacturerColors list), read there
                    own = self.car.get("materials/" + key)
                    self.raw[key] = modelbin.material_base(self.tz.read(own)) if own else ("", {})
            return self.raw[key]

        def base(self, game_path):
            """(FM2023-form shader, FM2023-form parameters): a paint path keeps its colour (factory_colours)."""
            if game_path not in self.bases:
                shader, params = self.fm7_base(game_path)
                self.bases[game_path] = (fm2023_form(game_path)[1] if shader else "", self._translate(shader, params))
            return self.bases[game_path]

        def mean(self, game_path):
            v = self.virtual.get(game_path.lower())
            if v is not None:
                w, h, px = v
                return tuple(sum(px[k::4]) / (w * h) for k in range(4))
            if game_path not in self.means:
                info = self._info(game_path)
                try:
                    self.means[game_path] = modelbin.swatch_mean(self.tz.read(info)) if info else None
                except ValueError:
                    self.means[game_path] = None
            return self.means[game_path]

        def texture(self, game_path, size, square=True):
            v = self.virtual.get(game_path.lower())
            if v is not None:
                # a composed picture: the level `size` wide, each texel the mean of the f x f it covers
                w, h, px = v
                f = max(1, w // size)
                tw, th = w // f, h // f
                if f == 1:
                    rgba = px
                else:
                    out = bytearray(tw * th * 4)
                    for y in range(th):
                        for x in range(tw):
                            acc = [0, 0, 0, 0]
                            for dy in range(f):
                                o = ((y * f + dy) * w + x * f) * 4
                                for dx in range(f):
                                    for k in range(4):
                                        acc[k] += px[o + dx * 4 + k]
                            out[(y * tw + x) * 4:(y * tw + x) * 4 + 4] = bytes(round(a / (f * f)) for a in acc)
                    rgba = bytes(out)
                if not square:
                    return (tw, th, rgba) if tw == size else None
                return rgba if (tw, th) == (size, size) else None
            info = self._info(game_path)
            if info is None:
                return None
            data = self.tz.read(info)
            w = modelbin.swatch_info(data)[0]
            level = max(0, (w // size).bit_length() - 1)
            tw, th, rgba = modelbin.swatch_rgba(data, level)
            if not square:
                return (tw, th, bytes(rgba)) if tw == size else None
            return bytes(rgba) if (tw, th) == (size, size) else None

        def params(self, data):
            got = modelbin.material_instance(data)
            if got is None:
                return {}
            base_path, over = got
            shader, params = self.fm7_base(base_path)
            eff = dict(params)
            eff.update(over)
            return self._translate(shader, eff)

        def resolve(self, name, data):
            got = modelbin.material_instance(data)
            if got is None:
                return fm23car.Mat(name)
            base_path, over = got
            shader, params = self.fm7_base(base_path)
            raw = dict(params)
            raw.update(over)
            eff = self._translate(shader, raw)
            base2, shader2 = fm2023_form(base_path)
            fam = fm23car.family_of(base2, shader2)
            folder = base_path.lower().replace("/", "\\").split("\\materials\\", 1)[-1].rpartition("\\")[0]
            # a lamp's lit face on a baked-light (radiosity) material: FM7 gives it a light channel and an emissive colour
            # (the head lamps' low / high beams), so it is a lamp
            if fam != "emitter" and folder.endswith("radiosity") and LIGHT_CHANNEL in eff and EMISSIVE_TINT in eff:
                base2 = "Game:\\Media\\cars\\_library\\materials\\_fmnext\\lamp\\emitter_ch1_fm7.materialbin"
                shader2 = "Game:\\Media\\_library\\shaders\\car_standard_emissive\\car_standard_emissive.shaderbin"
                fam = fm23car.family_of(base2, shader2)
            # a lamp material without a light channel is a reflector (FM2023 keeps them apart by base material), unless a
            # light mask picks its functions
            if fam == "emitter" and LIGHT_CHANNEL not in eff and not light_mask(raw):
                base2 = base2.replace("lamp\\emitter_ch1", "reflector\\reflector")
                shader2 = shader2.replace("car_standard_emissive", "car_reflector")
                fam = fm23car.family_of(base2, shader2)
            tint = eff.get(TINT, (None, None))[1]
            tex = eff.get(BASE_TEX, (None, None))[1]
            mean = self.mean(tex) if tex else None
            colour = None
            if fam in ("paint", "wheelpaint") and PAINT_BASE in eff:
                colour = tuple(fm23car._srgb(eff[PAINT_BASE][1][k]) for k in range(3))
            elif fam == "emitter" and EMISSIVE_TINT in eff:
                colour = tuple(fm23car._srgb(min(1.0, eff[EMISSIVE_TINT][1][k])) for k in range(3))
            elif tint or mean:
                colour = tuple(fm23car._srgb((tint[k] if tint else 1.0) * (fm23car._lin(mean[k]) if mean else 1.0))
                               for k in range(3))
            mat = fm23car.Mat(name, base2, shader2, fam, colour, eff)
            return mat

    return Library


# ----------------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("parts")
    p.add_argument("zip")
    p = sub.add_parser("materials")
    p.add_argument("zip")
    p.add_argument("--fm7", required=True, help="the folder holding the FM7 `media` folder")
    args = ap.parse_args()
    import fm23car
    if args.cmd == "parts":
        r = Reader(fm23car.PARTS.get)
        for rel, md in r.entries(args.zip):
            if isinstance(md, View):
                print(f"{rel:70s} {fm23car.PARTS.get(rel.rsplit('/', 1)[-1][:-9].lower(), '-'):14s} "
                      f"{sum(m['tris'] for m in md.meshes if '0' in m['levels'])} LOD0 triangles")
        for s in r.split:
            print("split:", s)
        return
    lib = library_class()(args.fm7, args.zip)
    seen = set()
    for rel, data in modelbin.entries(args.zip, ("scene/*.modelbin",)):
        md = modelbin.Model(data)
        for mid, name in sorted(md.materials.items()):
            m = lib.resolve(name, md.material_data[mid])
            got = modelbin.material_instance(md.material_data[mid])
            key = (name, got[0] if got else "")
            if key in seen:
                continue
            seen.add(key)
            eff = m.eff
            extra = []
            for h, label in ((GLASS_TINT, "glass"), (LIGHT_CHANNEL, "ch"), (EMISSIVE_TINT, "em"), (TINT, "tint")):
                if h in eff:
                    v = eff[h][1]
                    extra.append(f"{label} " + (str(v) if not isinstance(v, tuple) else
                                                "(" + ", ".join(f"{x:.3f}" for x in v[:3]) + ")"))
            if BASE_TEX in eff:
                extra.append("tex " + eff[BASE_TEX][1].rsplit("\\", 1)[-1][:40])
            print(f"{rel.rsplit('/', 1)[-1][:-9]:28s} {name[:34]:34s} {(got[0] if got else '').lower().split('materials\\\\')[-1][:46]:46s}"
                  f" {m.family:11s} {str(m.colour):16s} {'; '.join(extra)}")
    lib.close()


if __name__ == "__main__":
    main()
