#!/usr/bin/env python3
"""New car manufacturers (makes) for the ported cars: database rows, strings, logos and affinity badges,
shipped in the shared strings pack.

    python hzmakes.py list                      the registry's makes (horizon_ports.json "makes")
    python hzmakes.py check                     every id, code, logo name and string key against FM4
                                                (disc + title update + all its packs) and each other
    python hzmakes.py art [code ...] [--out <dir>]
                                                the six logo images per make as the build makes them
                                                (PNG, for a look), with where each came from
    python hzmakes.py import-art <code> <source> [<source> ...] [--white-from-dark]
                                                another game's logos into the make's art folder; a
                                                source is a PNG / .xds / <zip>::<member> pattern with
                                                {folder} (each Manufacturer_Logos* folder name)

A make is what FM4's own 2013 SRT Viper pack (offer 36, make 104 VIP) ships for its new make:
  - a List_CarMake row (ID, DisplayName and Profile as List_CarMake.str strings IDS_DisplayName_<id> /
    IDS_Profile_<id>, ManufacturerCode, CountryID -> List_Country (flag and country name on the
    dealership tile), IconPath = the _I logo, IconPathLight = the _SM logo, IconPathBase = the <base> of
    every logo file name L_MAN_<base>_Logo);
  - L_MAN_<base>_Logo.xds in the six media\\UI\\Textures\\UI4\\Logos\\Manufacturer_Logos* folders;
  - three List_BadgeAndTitleUnlocks rows (affinity levels 1, 10, 25: "<make> Fan / Enthusiast /
    Aficionado", badge = the _SM logo, badge-selection image = the _SM_wtbg logo) with their
    List_BadgeAndTitleUnlocks.str strings, and the rule that unlocks them,
    media\\GameTunableSettings\\BadgesAndTitles\\<offer>.xml: <Manufacturer id=.../>, testValue AFFINITY;
  - Livery_DecalsSortOrder rows (the livery editor's decal list for cars of the make, by MakeID): the
    make's own decal (Sequence 1) and FM4's common 45 (Sequence 2-11, the same for every make);
  - the make's own decal: a Livery_Decals row (ID, Filename, DisplayName as a Livery_Decals.str string,
    AlphaSort) and its file media\\Livery\\decals\\decal<id + 1>.carbin, the full-colour logo filling a
    256x256 image (format at DECAL_DIR below).
Everything else per make is computed by the game from these rows: affinity
(Career_Affinity, keyed by MakeId), the dealership's make grid, the car lists, the parts discount.

The shared strings pack (hzstrings.py) carries all of it: List_CarMake.str / List_BadgeAndTitleUnlocks.str
entries in its string zip, and a main zip <offer>_pri_65.zip with the database patch
media\\db\\patch\\<offer * 1000>_merge.slt, the logos and the badge rule file.  hzcar_db.fm4_db() applies
the same rows to FM4's database, so ports can name a new make (registry `make` = its id).

Registry entry (horizon_ports.json "makes", one per make; ids are fixed once allocated: a save keeps
them in Career_Affinity.GroupId and BadgeTitleUnlocks.UnlockId):
  id, code (ManufacturerCode), base (IconPathBase), country (List_Country id), name (DisplayName, every
  language), profile (the make's text, every language; "\\n" = line break), art (folder of the logo
  PNGs, relative to the repository root), unlock_ids [3], unlock_names / make_names (string names whose
  16-bit keys are free in FM4's tables, see `check`), badge_rule (the rule's `id`; its hash keys the
  save's progress row, so it never changes), badge_category / badge_sort (the badge list's
  grouping: FM4 sorts affinity badges alphabetically, 4 = A-C, 5 = D-J, 6 = K-M, 7 = N-R, 8 = S-Z),
  decal_row_base (first Livery_DecalsSortOrder ID; the common rows, then the own decal's), decal_id
  (Livery_Decals ID of the make's own decal; none = no own decal), decal_name (its Livery_Decals.str
  string name), decal_from (optional: another game's decal, <zip>::<member> relative to the repository
  root, whose image levels go into FM4's container as they are; else the decal is drawn from the art:
  decal.png at 256x256, or the colour master / colour logo scaled to fill it), id_why, source.
The text file make_texts.txt beside this one, when present, overrides `name` and `profile`
(<code>.name = ..., <code>.profile = ...).
A make of a car not released yet lives beside the registry (PRIVATE below): used only
with FM4EVER_UNRELEASED=1, never shipped.

Logo art (<art>\\, PNG, 32-bit with alpha): per Manufacturer_Logos* folder either the exact file
<folder>.png at FM4's size (used as drawn; with the make's `art_fit` true it is cropped to its outline
and scaled down into FM4's margins, VARIANTS, as another game's art that fills its slots more than
FM4's own: Horizon's Bowler), or it is made from master_white.png / master_colour.png (any size; the
logo cropped to its outline, scaled to fit the slot, the LG one with a soft shadow), or, with no art at
all, a placeholder (the make's name in a block font, "PLACEHOLDER" under it).  Which folder wants a
white logo and which a full-colour one is VARIANTS below.

Stdlib only.
"""
import argparse
import json
import re
import shutil
import struct
import os
import sys
from collections import OrderedDict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import strtable                                   # noqa: E402
import xds                                        # noqa: E402

ROOT = HERE.parents[1]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
REGISTRY = HERE / "horizon_ports.json"
TEXT_FILE = HERE / "make_texts.txt"


def repo_file(rel):
    """A registry path relative to the repository: data\\... through DATA (FM4_DATA), the rest under ROOT."""
    p = Path(str(rel).replace("\\", "/"))
    if p.parts and p.parts[0].lower() == "data":
        return DATA.joinpath(*p.parts[1:])
    return ROOT / p

LOGO_DIR = "GAME:\\Media\\UI\\Textures\\UI4\\Logos\\"
# folder: (width, height, tone, content box as a fraction of the canvas, shown by) - sizes as FM4's
# own DLC make (L_MAN_VIP_Logo.xds, pack 36) and Horizon's; tones and screens
VARIANTS = OrderedDict([
    ("Manufacturer_Logos_LG", (882, 315, "white", (0.70, 0.80), "big logo above a make's cars (dealership, car select)")),
    ("Manufacturer_Logos_I", (220, 184, "white", (0.85, 0.80), "loading screens, level-up rewards, car header")),
    ("Manufacturer_Logos", (220, 123, "colour", (0.75, 0.78), "the dealership's make grid (light tiles)")),
    ("Manufacturer_Logos_kinect", (492, 246, "colour", (0.70, 0.68), "Autovista / Kinect make select")),
    ("Manufacturer_Logos_SM", (132, 80, "white", (0.97, 0.95), "car lists, affinity page, upgrade shop, badges")),
    ("Manufacturer_Logos_SM_wtbg", (132, 80, "colour", (0.97, 0.95), "badge selection grid (white background)")),
])
AFFINITY_LEVELS = (1, 10, 25)                     # FM4's affinity badge rule levels (BadgeAndTitleRules.xml)
TITLE_WORDS = ("Fan", "Enthusiast", "Aficionado")  # FM4's three title strings per make (EN)


# The makes of cars not released yet: beside the registry ("makes", the same entry form, plus
# optional "leak_words": other words of the make no shipped file may hold), a development file setup never stages
# and that no shipped file holds. Its makes join the registry's only with
# FM4EVER_UNRELEASED=1 in the environment, so an ordinary build (setup's on a player's PC, a release's) holds none
# of their rows, strings or logos. Releasing a make: its entry moves into horizon_ports.json "makes" (ids unchanged).
PRIVATE = HERE / "makes_unreleased.json"


def private_makes(path=PRIVATE):
    """The unreleased makes, whatever the environment (the leak checks' words; [] when the file is not there)."""
    p = Path(path)
    return json.loads(p.read_text(encoding="utf-8")).get("makes", []) if p.is_file() else []


def private_words(path=PRIVATE):
    """The words no shipped file may hold: each unreleased make's name and leak_words (4 characters or more)."""
    words = []
    for m in private_makes(path):
        for w in [m.get("name")] + list(m.get("leak_words", [])):
            if w and len(w) >= 4 and w not in words:
                words.append(w)
    return words


def with_private(reg):
    """The registry with the unreleased makes after its own (a copy), only with FM4EVER_UNRELEASED=1; else as it is."""
    if os.environ.get("FM4EVER_UNRELEASED") != "1":
        return reg
    have = {m["id"] for m in reg.get("makes", [])}
    extra = [m for m in private_makes() if m["id"] not in have]
    if not extra:
        return reg
    reg = dict(reg)
    reg["makes"] = list(reg.get("makes", [])) + extra
    return reg


def load_registry(path=REGISTRY):
    return with_private(json.loads(Path(path).read_text(encoding="utf-8")))


def text_overrides(path=TEXT_FILE):
    """{code: {"name": .., "profile": ..}} from make_texts.txt (key = value lines,
    keys <code>.name / <code>.profile; "\\n" in a value = line break)."""
    out = {}
    p = Path(path)
    if not p.is_file():
        return out
    for line in p.read_text(encoding="utf-8").splitlines():
        m = re.match(r"^\s*([A-Za-z0-9]+)\.(name|profile)\s*=\s*(.*?)\s*$", line)
        if m:
            out.setdefault(m.group(1).upper(), {})[m.group(2)] = m.group(3).replace("\\n", "\n")
    return out


def makes_of(reg, text_path=TEXT_FILE):
    """The registry's makes with the player's text applied (a copy; the registry is not changed)."""
    over = text_overrides(text_path)
    out = []
    for m in with_private(reg).get("makes", []):
        m = dict(m)
        for k, v in over.get(m["code"].upper(), {}).items():
            if v:
                m[k] = v
        out.append(m)
    return out


def make_by_id(makes, make_id):
    return next((m for m in makes if m["id"] == int(make_id)), None)


# ----------------------------------------------------------------------------------------------
# Database rows

def logo_path(folder, base):
    return f"{LOGO_DIR}{folder}\\L_MAN_{base}_Logo.tga"


def sid(name, table):
    """The database form `_&<n>` of a string name in a table: (table hash << 16) | key."""
    return f"_&{(strtable.key_hash(table) << 16) | strtable.key_hash(name)}"


def rule_hash(rule_id):
    """The badge rule's RuleId in <prefix>BadgeTitleProgress: sub_828D3F68 over the rule's `id`
    attribute (read by sub_823D2640): h = 0x1505; per byte h ^= (h << 5) + (h >> 2) + c, signed
    bytes, the loop run over the string twice."""
    h = 0x1505
    for _ in range(2):
        for c in rule_id.encode("ascii"):
            c = c - 256 if c >= 128 else c
            h = (h ^ (((h << 5) + (h >> 2) + c) & 0xFFFFFFFF)) & 0xFFFFFFFF
    return h - (1 << 32) if h >= 1 << 31 else h


def rule_id(m):
    """The registry's fixed rule name (its hash is the save's key for the progress)."""
    return m["badge_rule"]


def decal_template(f):
    """FM4's per-make decal list without the make's own decal: (Sequence, Livery_DecalID) of
    Livery_DecalsSortOrder Sequence >= 2, the same 45 rows for every make (checked over all makes)."""
    lists = {}
    for mk, seq, dec in f.execute("SELECT MakeID, Sequence, Livery_DecalID FROM Livery_DecalsSortOrder "
                                  "WHERE Sequence >= 2 ORDER BY MakeID, Sequence, ID"):
        lists.setdefault(mk, []).append((seq, dec))
    common = lists.get(11)                           # Dodge, a disc make; every make has the same rows
    if not common or sum(1 for v in lists.values() if v == common) < len(lists) // 2:
        raise SystemExit("FM4's Livery_DecalsSortOrder has no common decal list")
    return common


def rows(f, makes):
    """{table: [OrderedDict]} of every new make, in FM4's column order (f: FM4's merged database)."""
    from hzcar_db import columns
    out = OrderedDict((t, []) for t in ("List_CarMake", "List_BadgeAndTitleUnlocks", "Livery_Decals",
                                        "Livery_DecalsSortOrder"))
    decals = decal_template(f)
    for m in makes:
        names = m["make_names"]
        r = OrderedDict([("ID", m["id"]), ("DisplayName", sid(names[0], "List_CarMake")),
                         ("ManufacturerCode", m["code"]), ("CountryID", m["country"]),
                         ("IconPath", logo_path("Manufacturer_Logos_I", m["base"])),
                         ("IconPathLight", logo_path("Manufacturer_Logos_SM", m["base"])),
                         ("IconPathBase", m["base"]), ("Profile", sid(names[1], "List_CarMake"))])
        out["List_CarMake"].append(OrderedDict((c, r[c]) for c in columns(f, "List_CarMake")))
        for i, uid in enumerate(m["unlock_ids"]):
            title, desc = m["unlock_names"][i]
            r = OrderedDict([("UnlockId", uid), ("UnlockCategory", m["badge_category"]), ("UnlockLevel", i + 1),
                             ("UnlockName", f"{m['base']}_Affinity_{i + 1}"),
                             ("UnlockDescription", sid(desc, "List_BadgeAndTitleUnlocks")),
                             ("UnlockBadgeTexture", logo_path("Manufacturer_Logos_SM", m["base"])),
                             ("BadgeSelectionTexture", logo_path("Manufacturer_Logos_SM_wtbg", m["base"])),
                             ("UnlockTitleString", sid(title, "List_BadgeAndTitleUnlocks")),
                             ("HasBadge", 1), ("HasTitle", 1), ("SortOrder", m["badge_sort"] + i), ("IsSecret", 0)])
            out["List_BadgeAndTitleUnlocks"].append(
                OrderedDict((c, r[c]) for c in columns(f, "List_BadgeAndTitleUnlocks")))
        if m.get("decal_id") is not None:
            # the make's own decal: a Livery_Decals row (as pack 36's Viper, 521) and Sequence 1 of its list
            r = OrderedDict([("ID", m["decal_id"]), ("Filename", DECAL_DIR + decal_file(m)),
                             ("DisplayName", sid(m["decal_name"], "Livery_Decals")), ("AlphaSort", m["name"])])
            out["Livery_Decals"].append(OrderedDict((c, r[c]) for c in columns(f, "Livery_Decals")))
            r = OrderedDict([("ID", m["decal_row_base"] + len(decals)), ("MakeID", m["id"]), ("Sequence", 1),
                             ("Livery_DecalID", m["decal_id"])])
            out["Livery_DecalsSortOrder"].append(OrderedDict((c, r[c]) for c in columns(f, "Livery_DecalsSortOrder")))
        for n, (seq, dec) in enumerate(decals):
            r = OrderedDict([("ID", m["decal_row_base"] + n), ("MakeID", m["id"]), ("Sequence", seq),
                             ("Livery_DecalID", dec)])
            out["Livery_DecalsSortOrder"].append(OrderedDict((c, r[c]) for c in columns(f, "Livery_DecalsSortOrder")))
    return out


def apply(f, makes):
    """Insert the makes' rows into FM4's (in-memory) database, as the shared pack's patch does."""
    if not makes:
        return 0
    n = 0
    for t, rs in rows(f, makes).items():
        for r in rs:
            f.execute(f"INSERT OR REPLACE INTO [{t}] VALUES ({','.join('?' * len(r))})", list(r.values()))
            n += 1
    f.commit()
    return n


def write_patch(f, makes, path):
    from hzcar_db import write_patch as wp
    wp(f, rows(f, makes), path)


def badge_xml(makes):
    """The rule file: one RuleDefinition per make, as FM4's DLC makes have theirs (pack 36's 36.xml)."""
    lines = ["<BadgeAndTitleRuleList>", "",
             "  <!-- FM4ever: affinity badges of the makes the ported cars add -->"]
    for m in makes:
        lines += ["", f'  <RuleDefinition id="{rule_id(m)}">', "    <Preconditions>",
                  f'      <Manufacturer id="{m["id"]}" />  <!-- {m["name"]} -->', "    </Preconditions>",
                  '    <TriggerLevels testValue="AFFINITY">']
        lines += [f'      <Trigger value="{lv}" unlockId="{uid}" />' for lv, uid in zip(AFFINITY_LEVELS, m["unlock_ids"])]
        lines += ["    </TriggerLevels>", "  </RuleDefinition>"]
    lines += ["", "</BadgeAndTitleRuleList>", ""]
    return "\r\n".join(lines).encode("ascii", "replace")


# ----------------------------------------------------------------------------------------------
# Strings

def badge_texts(tables, lang, template_ids, template_name, name):
    """(title, description) x 3 in one language: FM4's own strings of a template make's affinity badges
    with its name replaced, when the name appears in all six; else the English pattern."""
    t = tables.get(lang)
    out = []
    for i, uid in enumerate(template_ids):
        title = desc = None
        if t is not None:
            ti = t.text.get(strtable.key_hash(f"IDS_UnlockTitleString_{uid}"))
            de = t.text.get(strtable.key_hash(f"IDS_UnlockDescription_{uid}"))
            if ti and de and template_name in ti and template_name in de:
                title, desc = ti.replace(template_name, name), de.replace(template_name, name)
        out.append((title, desc))
    if any(x is None for pair in out for x in pair):
        out = [(f"{name} {w}", f"Reach {name} Affinity Level {lv}") for w, lv in zip(TITLE_WORDS, AFFINITY_LEVELS)]
    return out


# FM4's own affinity badges of the Jaguar (unlock ids 217-219): the template whose name every language
# keeps in Latin letters (checked by `check`; a language without it falls back to English)
BADGE_TEMPLATE = ((217, 218, 219), "Jaguar")


def add_strings(lang, table_name, st, makes, all_tables=None):
    """Add the makes' entries to one language's List_CarMake.str, List_BadgeAndTitleUnlocks.str or
    Livery_Decals.str (strtable.StrTable, changed in place).  all_tables: {lang: List_BadgeAndTitleUnlocks.str} for the
    localized badge texts.  Returns the entries added [(name, text)]."""
    added = []
    for m in makes:
        if table_name.lower() == "list_carmake.str":
            pairs = [(m["make_names"][0], m["name"]), (m["make_names"][1], m["profile"])]
        elif table_name.lower() == "list_badgeandtitleunlocks.str":
            texts = badge_texts(all_tables or {lang: st}, lang, BADGE_TEMPLATE[0], BADGE_TEMPLATE[1], m["name"])
            pairs = []
            for (tname, dname), (title, desc) in zip(m["unlock_names"], texts):
                pairs += [(tname, title), (dname, desc)]
        elif table_name.lower() == "livery_decals.str":
            # the decal's name in the livery editor: the make's name, as FM4's make decals are named
            pairs = [(m["decal_name"], m["name"])] if m.get("decal_name") else []
        else:
            return added
        for name, text in pairs:
            st.add(name, text)                    # refuses a key held by another name
            added.append((name, text))
    return added


# ----------------------------------------------------------------------------------------------
# Images (RGBA bytearrays, row-major, 4 bytes per pixel)

class Image:
    def __init__(self, w, h, px=None):
        self.w, self.h = w, h
        self.px = bytearray(px) if px is not None else bytearray(w * h * 4)

    @classmethod
    def load(cls, path):
        w, h, rgba, _ = xds.read_png(path)
        return cls(w, h, rgba)

    def save(self, path):
        Path(path).parent.mkdir(parents=True, exist_ok=True)
        xds.write_png(str(path), self.w, self.h, bytes(self.px))

    def bbox(self, thr=8):
        x0, y0, x1, y1 = self.w, self.h, -1, -1
        a = self.px[3::4]
        for y in range(self.h):
            row = a[y * self.w:(y + 1) * self.w]
            hit = [x for x in range(self.w) if row[x] > thr]
            if hit:
                x0, x1 = min(x0, hit[0]), max(x1, hit[-1])
                y0, y1 = min(y0, y), max(y1, y)
        return None if x1 < 0 else (x0, y0, x1 + 1, y1 + 1)

    def crop(self, box):
        x0, y0, x1, y1 = box
        out = Image(x1 - x0, y1 - y0)
        for y in range(y0, y1):
            out.px[(y - y0) * out.w * 4:(y - y0 + 1) * out.w * 4] = self.px[(y * self.w + x0) * 4:(y * self.w + x1) * 4]
        return out

    def resize(self, nw, nh):
        """Area-average resample (premultiplied alpha), separable; also fine for mild upscaling."""
        def axis(src, sw, sh, dw, horizontal):
            n_out = dw
            n_in = sw if horizontal else sh
            lines = sh if horizontal else sw
            scale = n_in / n_out
            weights = []
            for o in range(n_out):
                a, b = o * scale, (o + 1) * scale
                if b - a < 1:                       # upscale: linear between neighbours
                    c = (a + b) / 2 - 0.5
                    i0 = max(0, min(n_in - 1, int(c // 1)))
                    i1 = min(n_in - 1, i0 + 1)
                    t = min(1.0, max(0.0, c - i0))
                    weights.append([(i0, 1 - t), (i1, t)])
                    continue
                ws, i = [], int(a)
                while i < b and i < n_in:
                    w = min(b, i + 1) - max(a, i)
                    if w > 0:
                        ws.append((i, w / (b - a)))
                    i += 1
                weights.append(ws)
            dst = [0.0] * ((dw if horizontal else sw) * (sh if horizontal else dw) * 4)
            ow = dw if horizontal else sw
            for ln in range(lines):
                for o, ws in enumerate(weights):
                    acc = [0.0, 0.0, 0.0, 0.0]
                    for i, w in ws:
                        k = ((ln * sw + i) if horizontal else (i * sw + ln)) * 4
                        acc[0] += src[k] * w
                        acc[1] += src[k + 1] * w
                        acc[2] += src[k + 2] * w
                        acc[3] += src[k + 3] * w
                    k = ((ln * ow + o) if horizontal else (o * ow + ln)) * 4
                    dst[k:k + 4] = acc
            return dst
        pre = [0.0] * (self.w * self.h * 4)
        for i in range(self.w * self.h):
            a = self.px[i * 4 + 3] / 255.0
            pre[i * 4] = self.px[i * 4] * a
            pre[i * 4 + 1] = self.px[i * 4 + 1] * a
            pre[i * 4 + 2] = self.px[i * 4 + 2] * a
            pre[i * 4 + 3] = self.px[i * 4 + 3]
        tmp = axis(pre, self.w, self.h, nw, True)
        res = axis(tmp, nw, self.h, nh, False)
        out = Image(nw, nh)
        for i in range(nw * nh):
            a = res[i * 4 + 3]                      # 0..255; colour channels hold colour * a / 255
            if a > 0.5:
                k = 255.0 / a
                out.px[i * 4:i * 4 + 4] = bytes((min(255, int(res[i * 4] * k + 0.5)),
                                                 min(255, int(res[i * 4 + 1] * k + 0.5)),
                                                 min(255, int(res[i * 4 + 2] * k + 0.5)),
                                                 min(255, int(a + 0.5))))
        return out

    def paste(self, other, x0, y0):
        """Alpha-composite `other` over this image at (x0, y0)."""
        for y in range(other.h):
            ty = y + y0
            if not 0 <= ty < self.h:
                continue
            for x in range(other.w):
                tx = x + x0
                if not 0 <= tx < self.w:
                    continue
                s = (y * other.w + x) * 4
                sa = other.px[s + 3]
                if sa == 0:
                    continue
                d = (ty * self.w + tx) * 4
                da = self.px[d + 3]
                oa = sa + da * (255 - sa) // 255
                for c in range(3):
                    self.px[d + c] = (other.px[s + c] * sa + self.px[d + c] * da * (255 - sa) // 255) // max(oa, 1)
                self.px[d + 3] = oa

    def tinted(self, rgb):
        out = Image(self.w, self.h, self.px)
        for i in range(self.w * self.h):
            out.px[i * 4:i * 4 + 3] = bytes(rgb)
        return out

    def inverted_luma(self):
        """Dark art on a white slot -> light art for a dark slot: RGB -> 255 - luminance (grey)."""
        out = Image(self.w, self.h, self.px)
        for i in range(self.w * self.h):
            r, g, b = self.px[i * 4:i * 4 + 3]
            v = 255 - (r * 299 + g * 587 + b * 114) // 1000
            out.px[i * 4:i * 4 + 3] = bytes((v, v, v))
        return out

    def mean_luma(self):
        tot = n = 0
        for i in range(self.w * self.h):
            a = self.px[i * 4 + 3]
            if a > 128:
                r, g, b = self.px[i * 4:i * 4 + 3]
                tot += (r * 299 + g * 587 + b * 114) // 1000
                n += 1
        return tot / n if n else 255

    def shadowed(self, radius=6, dx=4, dy=6, opacity=0.6):
        """This image over a soft black shadow (box blur x3 of the alpha), as FM4's LG logos."""
        a = [self.px[i * 4 + 3] for i in range(self.w * self.h)]

        def blur(vals, w, h):
            for horizontal in (True, False):
                for _ in range(3):
                    out = [0.0] * (w * h)
                    n = 2 * radius + 1
                    for ln in range(h if horizontal else w):
                        size = w if horizontal else h
                        idx = (lambda i: ln * w + i) if horizontal else (lambda i: i * w + ln)
                        s = sum(vals[idx(min(max(j, 0), size - 1))] for j in range(-radius, radius + 1))
                        for i in range(size):
                            out[idx(i)] = s / n
                            s += vals[idx(min(i + radius + 1, size - 1))] - vals[idx(max(i - radius, 0))]
                    vals = out
            return vals
        sh = blur(a, self.w, self.h)
        out = Image(self.w, self.h)
        for y in range(self.h):
            for x in range(self.w):
                sx, sy = x - dx, y - dy
                if 0 <= sx < self.w and 0 <= sy < self.h:
                    out.px[(y * self.w + x) * 4 + 3] = int(sh[sy * self.w + sx] * opacity)
        out.paste(self, 0, 0)
        return out


def fit(img, w, h, box, enlarge=True):
    """The logo cropped to its outline and scaled into w x h (content box fractions `box`), centred;
    with enlarge=False a logo already inside the box keeps its size."""
    bb = img.bbox()
    if bb is None:
        raise SystemExit("the art is fully transparent")
    src = img.crop(bb)
    s = min(w * box[0] / src.w, h * box[1] / src.h)
    if not enlarge:
        s = min(s, 1.0)
    nw, nh = max(1, round(src.w * s)), max(1, round(src.h * s))
    canvas = Image(w, h)
    canvas.paste(src.resize(nw, nh), (w - nw) // 2, (h - nh) // 2)
    return canvas


# A 5x7 block font for placeholders (capitals, digits and a few marks)
FONT = {
    "A": "01110 10001 10001 11111 10001 10001 10001", "B": "11110 10001 10001 11110 10001 10001 11110",
    "C": "01110 10001 10000 10000 10000 10001 01110", "D": "11110 10001 10001 10001 10001 10001 11110",
    "E": "11111 10000 10000 11110 10000 10000 11111", "F": "11111 10000 10000 11110 10000 10000 10000",
    "G": "01110 10001 10000 10111 10001 10001 01111", "H": "10001 10001 10001 11111 10001 10001 10001",
    "I": "01110 00100 00100 00100 00100 00100 01110", "J": "00111 00010 00010 00010 00010 10010 01100",
    "K": "10001 10010 10100 11000 10100 10010 10001", "L": "10000 10000 10000 10000 10000 10000 11111",
    "M": "10001 11011 10101 10101 10001 10001 10001", "N": "10001 11001 11001 10101 10011 10011 10001",
    "O": "01110 10001 10001 10001 10001 10001 01110", "P": "11110 10001 10001 11110 10000 10000 10000",
    "Q": "01110 10001 10001 10001 10101 10010 01101", "R": "11110 10001 10001 11110 10100 10010 10001",
    "S": "01111 10000 10000 01110 00001 00001 11110", "T": "11111 00100 00100 00100 00100 00100 00100",
    "U": "10001 10001 10001 10001 10001 10001 01110", "V": "10001 10001 10001 10001 10001 01010 00100",
    "W": "10001 10001 10001 10101 10101 10101 01010", "X": "10001 10001 01010 00100 01010 10001 10001",
    "Y": "10001 10001 01010 00100 00100 00100 00100", "Z": "11111 00001 00010 00100 01000 10000 11111",
    "0": "01110 10001 10011 10101 11001 10001 01110", "1": "00100 01100 00100 00100 00100 00100 01110",
    "2": "01110 10001 00001 00010 00100 01000 11111", "3": "11110 00001 00001 01110 00001 00001 11110",
    "4": "00010 00110 01010 10010 11111 00010 00010", "5": "11111 10000 11110 00001 00001 10001 01110",
    "6": "00110 01000 10000 11110 10001 10001 01110", "7": "11111 00001 00010 00100 01000 01000 01000",
    "8": "01110 10001 10001 01110 10001 10001 01110", "9": "01110 10001 10001 01111 00001 00010 01100",
    " ": "00000 00000 00000 00000 00000 00000 00000", "-": "00000 00000 00000 11111 00000 00000 00000",
    "(": "00010 00100 01000 01000 01000 00100 00010", ")": "01000 00100 00010 00010 00010 00100 01000",
    ".": "00000 00000 00000 00000 00000 01100 01100", "&": "01100 10010 10100 01000 10101 10010 01101",
    "'": "00100 00100 01000 00000 00000 00000 00000", "/": "00001 00010 00010 00100 01000 01000 10000",
}


def text_image(text, scale, rgb):
    text = text.upper()
    cw = 6 * scale
    img = Image(max(1, len(text) * cw - scale), 7 * scale)
    for i, ch in enumerate(text):
        rows = FONT.get(ch, FONT["-"]).split()
        for gy, row in enumerate(rows):
            for gx, bit in enumerate(row):
                if bit == "1":
                    for yy in range(scale):
                        for xx in range(scale):
                            k = ((gy * scale + yy) * img.w + i * cw + gx * scale + xx) * 4
                            img.px[k:k + 4] = bytes((*rgb, 255))
    return img


def placeholder(name, w, h, tone, box):
    """The make's name in the block font with PLACEHOLDER under it, in the slot's tone."""
    rgb = (255, 255, 255) if tone == "white" else (24, 24, 24)
    big = text_image(name, 8, rgb)
    small = text_image("PLACEHOLDER", 3, rgb)
    gap = 10
    art = Image(max(big.w, small.w), big.h + gap + small.h)
    art.paste(big, (art.w - big.w) // 2, 0)
    art.paste(small, (art.w - small.w) // 2, big.h + gap)
    return fit(art, w, h, box)


def logo_images(m, log=print):
    """{folder: Image} for one make, from its art folder (or placeholders); logs where each came from."""
    art = repo_file(m["art"]) if m.get("art") else None
    masters = {}
    for tone in ("white", "colour"):
        p = art / f"master_{tone}.png" if art else None
        if p and p.is_file():
            masters[tone] = Image.load(p)
    out = OrderedDict()
    for folder, (w, h, tone, box, _) in VARIANTS.items():
        # a make's "logo_tones" {folder: "colour" | "white"}: FM4's own makes draw their full-colour emblem in the LG and _I
        # slots (Ferrari's shield, Lamborghini's crest)
        tone = (m.get("logo_tones") or {}).get(folder, tone)
        p = art / f"{folder}.png" if art else None
        if p and p.is_file():
            img = Image.load(p)
            if (img.w, img.h) != (w, h):
                raise SystemExit(f"{p}: {img.w}x{img.h}, the slot is {w}x{h}")
            if m.get("art_fit"):
                out[folder], how = fit(img, w, h, box, enlarge=False), f"{p.name} (fitted to FM4's margins)"
            else:
                out[folder], how = img, f"{p.name} (as drawn)"
        elif tone in masters:
            out[folder], how = fit(masters[tone], w, h, box), f"master_{tone}.png, scaled"
        elif masters:
            other = next(iter(masters.values()))
            if tone == "white" and other.mean_luma() < 90:
                src, how = other.inverted_luma(), "master_colour.png, dark art made light, scaled"
            else:
                src, how = other, f"master_{next(iter(masters))}.png (no {tone} master), scaled"
            out[folder] = fit(src, w, h, box)
        else:
            out[folder], how = placeholder(m["name"], w, h, tone, box), "PLACEHOLDER (no art yet)"
        if folder == "Manufacturer_Logos_LG" and "scaled" in how:
            out[folder] = out[folder].shadowed()
            how += ", soft shadow"
        log(f"    {folder:27} {w}x{h} {tone:6} <- {how}")
    return out


# FM4's UI logo texture header (every Manufacturer_Logos* file of pack 36, xds.py info): D3DBaseTexture
# Common 3, ReferenceCount 1, BaseFlush / MipFlush 0xFFFF0000, then the fetch constant: tiled,
# k_8_8_8_8_AS_16_16_16_16 (50), endian 8in32, swizzle ZYXW (0xC14), one level, packed mips, 2D.
def xds_bytes(img):
    pitch = xds.align(img.w, 32)
    level = xds.align(pitch * 4 * xds.align(img.h, 32), 4096)
    d0 = 0x80000000 | ((pitch >> 5) << 22) | 0xFE
    d2 = (img.w - 1) | ((img.h - 1) << 13)
    head = struct.pack(">7I", 3, 1, 0, 0, 0, 0xFFFF0000, 0xFFFF0000)
    head += struct.pack(">6I", d0, 0xB2, d2, 0xC14, 0, 0xA00)
    blank = xds.Xds(head + bytes(level), "blank")
    data = blank.encode_rgba(img.w, img.h, bytes(img.px))
    w, h, back = xds.Xds(data, "check").decode_rgba()
    if (w, h, bytes(back)) != (img.w, img.h, bytes(img.px)):
        raise SystemExit("xds encode/decode mismatch")
    return data


# Livery decals (media\Livery\Decals\decal<n>.carbin, the editor's decals; 465 of the 479 on
# FM4's disc): a flat square model whose material carries the image - 9 levels, 256x256 down to
# 1x1, each a big-endian 1 then A,R,G,B bytes per pixel (alpha not premultiplied; transparent
# pixels carry a nearby colour). The levels from 32x32 up are tiled (Xbox 360 2D tiling, pitch =
# width); FM4's own smaller levels follow no order its files agree on (they are seen only a few
# pixels wide), so ours are linear. Header and trailer are byte-identical in every FM4 decal;
# Forza Horizon's have the same levels with 4 more bytes before and after. A make's own decal is
# the full-colour logo filling the square (Sequence 1 of its Livery_DecalsSortOrder list).
DECAL_DIR = "GAME:\\Media\\Livery\\Decals\\"
DECAL_CONTAINER = ("data/extracted/disc1/media/Livery.zip", "decals/decal001.carbin")
DECAL_LEVELS, DECAL_SIZE, DECAL_FILE_BYTES = 9, 256, 350075
DECAL_BOX = (0.98, 0.98)                          # FM4's make decals fill the square (BMW, Land Rover)


def decal_file(m):
    """FM4's naming: Livery_Decals 521 is decal522.carbin (pack 36), 491 decal492.carbin (title update)."""
    return f"decal{m['decal_id'] + 1}.carbin"


def decal_levels_at(b):
    """(start, end) of the 9 image levels in a decal file, or None."""
    for o in range(min(len(b), 4096)):
        off = o
        for lvl in range(DECAL_LEVELS):
            if b[off:off + 4] != b"\x00\x00\x00\x01":
                break
            w = DECAL_SIZE >> lvl
            off += 4 + w * w * 4
        else:
            return o, off
    return None


def decal_container():
    """(header, trailer) of FM4's decal files, from the disc's decal001.carbin."""
    arc, member = DECAL_CONTAINER
    b = xds.read_spec(f"{repo_file(arc)}::{member}")
    at = decal_levels_at(b)
    if len(b) != DECAL_FILE_BYTES or at is None:
        raise SystemExit(f"{arc}::{member} is not the decal layout this script knows")
    return b[:at[0]], b[at[1]:]


def decal_art(m):
    """(256x256 Image, source name) for a decal drawn from the make's art: decal.png at 256x256 as drawn,
    else the colour master or the colour logo scaled to fill the square."""
    art = repo_file(m["art"])
    p = art / "decal.png"
    if p.is_file():
        img = Image.load(p)
        if (img.w, img.h) != (DECAL_SIZE, DECAL_SIZE):
            raise SystemExit(f"{p}: {img.w}x{img.h}, a decal is {DECAL_SIZE}x{DECAL_SIZE}")
        return img, p.name
    for name in ("master_colour.png", "Manufacturer_Logos_kinect.png", "Manufacturer_Logos.png"):
        p = art / name
        if p.is_file():
            return fit(Image.load(p), DECAL_SIZE, DECAL_SIZE, DECAL_BOX), f"{name}, scaled"
    raise SystemExit(f"make {m['code']}: no colour art for its decal in {art}")


def decal_levels(img):
    """The 9 levels of a 256x256 image as a decal stores them (without the 1 before each)."""
    px = bytearray(img.px)
    # transparent pixels take the logo's mean colour, so filtered edges keep its colour
    tot, at = [0, 0, 0], 0
    for i in range(0, len(px), 4):
        a = px[i + 3]
        at += a
        for c in range(3):
            tot[c] += px[i + c] * a
    mean = bytes(round(t / at) for t in tot) if at else bytes(3)
    for i in range(0, len(px), 4):
        if px[i + 3] == 0:
            px[i:i + 3] = mean
    out, cur, w = [], px, DECAL_SIZE
    for _ in range(DECAL_LEVELS):
        argb = bytearray(w * w * 4)
        for i in range(0, len(argb), 4):
            argb[i:i + 4] = bytes((cur[i + 3], cur[i], cur[i + 1], cur[i + 2]))
        if w >= 32:
            raw = bytearray(len(argb))
            xds.tile_into(raw, argb, w, w, w, 4)
            if xds.untile(raw, w, w, w, 4) != argb:
                raise SystemExit(f"decal level {w}x{w}: tiling does not round-trip")
        else:
            raw = argb
        out.append(bytes(raw))
        if w > 1:                                 # the next level: a 2x2 box, colour weighted by alpha
            nw = w // 2
            nxt = bytearray(nw * nw * 4)
            for y in range(nw):
                for x in range(nw):
                    q = [((2 * y + dy) * w + 2 * x + dx) * 4 for dy in (0, 1) for dx in (0, 1)]
                    a = sum(cur[k + 3] for k in q)
                    o = (y * nw + x) * 4
                    for c in range(3):
                        nxt[o + c] = (round(sum(cur[k + c] * cur[k + 3] for k in q) / a) if a
                                      else round(sum(cur[k + c] for k in q) / 4))
                    nxt[o + 3] = (a + 2) // 4
            cur, w = nxt, nw
    return out


def decal_bytes(m, log=print):
    """The make's decal file: another game's decal (registry decal_from, <zip>::<member>) with its image
    levels unchanged in FM4's container, or one drawn from the make's art."""
    head, tail = decal_container()
    if m.get("decal_from"):
        arc, _, member = m["decal_from"].partition("::")
        bundled = repo_file(m["art"]) / "decal_from.carbin"
        if not repo_file(arc).is_file() and bundled.is_file():
            # that game's files are not here (FM4ever Setup on a player's PC): the same decal,
            # shipped with setup's maker art (scripts\build\stage_converter.py)
            src = bundled.read_bytes()
        else:
            src = xds.read_spec(f"{repo_file(arc)}::{member}")
        at = decal_levels_at(src)
        if at is None:
            raise SystemExit(f"make {m['code']}: {m['decal_from']} has no decal image levels")
        body, how = src[at[0]:at[1]], f"{m['decal_from']} (its image in FM4's decal container)"
    else:
        img, how = decal_art(m)
        body = b"".join(b"\x00\x00\x00\x01" + lv for lv in decal_levels(img))
    data = head + body + tail
    if len(data) != DECAL_FILE_BYTES or decal_levels_at(data) != (len(head), len(head) + len(body)):
        raise SystemExit(f"make {m['code']}: decal does not have FM4's layout")
    log(f"    {'decal':27} {decal_file(m)} <- {how}")
    return data


def decal_preview(data):
    """The 256x256 level of a decal file as an Image (for a look)."""
    o, _ = decal_levels_at(data)
    lin = xds.untile(data[o + 4:o + 4 + DECAL_SIZE * DECAL_SIZE * 4], DECAL_SIZE, DECAL_SIZE, DECAL_SIZE, 4)
    img = Image(DECAL_SIZE, DECAL_SIZE)
    for i in range(0, len(lin), 4):
        img.px[i:i + 4] = bytes((lin[i + 1], lin[i + 2], lin[i + 3], lin[i]))
    return img


def pack_files(f, makes, offer, log=print):
    """[(path in the main zip, bytes)] of the shared pack's make content: the database patch, the
    logos and the badge rule file."""
    import tempfile
    files = []
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / f"{offer * 1000}_merge.slt"
        write_patch(f, makes, p)
        files.append((f"media/db/patch/{p.name}", p.read_bytes()))
    for m in makes:
        log(f"  make {m['id']} {m['code']} {m['name']!r} (L_MAN_{m['base']}_Logo)")
        for folder, img in logo_images(m, log).items():
            files.append((f"media/UI/Textures/UI4/Logos/{folder}/L_MAN_{m['base']}_Logo.xds", xds_bytes(img)))
        if m.get("decal_id") is not None:
            files.append((f"media/Livery/decals/{decal_file(m)}", decal_bytes(m, log)))
    files.append((f"media/GameTunableSettings/BadgesAndTitles/{offer}.xml", badge_xml(makes)))
    return files


# ----------------------------------------------------------------------------------------------
# Checks

# FM4's packs ship cumulative rule files <offer>.xml (30, 32, 34-38; pack 39 carries all of them, its
# zip listing in data\horizon\fm4dlc\C813A366\39_pri_65.list.txt).  30-36 are read from the extracted
# packs 34 and 36 (data\research\dlc34x, dlc36x); 37.xml and 38.xml (Ascari, Hudson / Triumph, Lincoln,
# 766 and 772 bytes, one rule per make like 36.xml) are not extracted: their rule names follow the
# packs' own pattern Drive_<make>.
FM4_PACK_RULES_NOT_EXTRACTED = ("Drive_Ascari", "Drive_Hudson", "Drive_Triumph", "Drive_Lincoln")


def fm4_badge_rules(fm4_root, fm4_dlc):
    """{rule id: file} of FM4's badge rules: the disc's BadgeAndTitleRules.xml and the packs' files."""
    from fzip import FZip
    out = {}
    disc = Path(fm4_root) / "media" / "GameTunableSettings" / "BadgesAndTitles"
    texts = [(p.name, p.read_text(encoding="utf-8", errors="replace")) for p in disc.glob("*.xml")]
    for z in sorted(Path(fm4_dlc).glob("*/Media/DLCZips/*_pri_65.zip")):
        fz = FZip(z)
        for i in fz.infos(["media/gametunablesettings/badgesandtitles/*.xml"]):
            texts.append((f"{z.parent.parent.parent.name}:{i.filename}", fz.read(i).decode("utf-8", "replace")))
        fz.close()
    for p in sorted((DATA / "research").glob("dlc*x/**/BadgesAndTitles/*.xml")):
        texts.append((str(p.relative_to(DATA)), p.read_text(encoding="utf-8", errors="replace")))
    for name, t in texts:
        for rid in re.findall(r'<RuleDefinition\s+id="([^"]+)"', t):
            out[rid] = name
    for rid in FM4_PACK_RULES_NOT_EXTRACTED:
        out.setdefault(rid, "packs 37/38 (name by pattern)")
    return out, [n for n, _ in texts]


def fm4_logo_bases(fm4_root):
    """Every <base> of an L_MAN_<base>_Logo file in FM4's disc UI textures (lower case): a pack mounts
    at priority 65 and cannot replace a disc file (80), and FM4's Chrysler Eagle (87) owns two names,
    L_MAN_EAG_Logo and L_MAN_Eagle_Logo."""
    from fzip import FZip
    z = FZip(Path(fm4_root) / "media" / "UI" / "Textures.zip")
    out = set()
    for i in z.infos():
        mm = re.match(r"(?i)ui4/logos/manufacturer_logos[^/]*/l_man_(.+)_logo\.xds$", i.filename)
        if mm:
            out.add(mm.group(1).lower())
    z.close()
    return out


def check(f, makes, fm4_tables, fm4_rules=None, log=print, logo_bases=None):
    """Problems [str] of the makes against FM4's merged database `f` (disc + title update + every FM4
    pack; without the new makes), FM4's string tables {table name: [StrTable per language]} and its badge
    rules {rule id: file}."""
    problems = []
    fm_ids = {r[0] for r in f.execute("SELECT ID FROM List_CarMake")}
    fm_codes = {r[0].upper() for r in f.execute("SELECT ManufacturerCode FROM List_CarMake")}
    fm_bases = {r[0].lower() for r in f.execute("SELECT IconPathBase FROM List_CarMake")}
    car_makes = {r[0] for r in f.execute("SELECT DISTINCT MakeID FROM Data_Car")}
    fm_unlocks = {r[0] for r in f.execute("SELECT UnlockId FROM List_BadgeAndTitleUnlocks")}
    fm_decal_rows = {r[0] for r in f.execute("SELECT ID FROM Livery_DecalsSortOrder")}
    fm_decals = {r[0] for r in f.execute("SELECT ID FROM Livery_Decals")}
    fm_decal_files = {r[0].lower().replace("\\", "/").rsplit("/", 1)[-1] for r in f.execute("SELECT Filename FROM Livery_Decals")}
    fm_countries = {r[0] for r in f.execute("SELECT CountryID FROM List_Country")}
    seen = {}
    for m in makes:
        tag = f"make {m.get('id')} {m.get('code')}"
        for k in ("id", "code", "base", "country", "name", "profile", "unlock_ids", "unlock_names", "make_names",
                  "badge_rule", "badge_category", "badge_sort", "decal_row_base"):
            if m.get(k) in (None, "", []):
                problems.append(f"{tag}: no {k}")
        if problems:
            continue
        if m["id"] in fm_ids or m["id"] in car_makes:
            problems.append(f"{tag}: make id {m['id']} is FM4's")
        if m["code"].upper() in fm_codes:
            problems.append(f"{tag}: manufacturer code {m['code']} is FM4's")
        if m["base"].lower() in fm_bases or m["base"].lower() in (logo_bases or ()):
            problems.append(f"{tag}: logo name L_MAN_{m['base']}_Logo is FM4's")
        if m["country"] not in fm_countries:
            problems.append(f"{tag}: country {m['country']} is not in List_Country")
        for u in m["unlock_ids"]:
            if u in fm_unlocks:
                problems.append(f"{tag}: unlock id {u} is FM4's")
        has_decal = m.get("decal_id") is not None
        rng = set(range(m["decal_row_base"], m["decal_row_base"] + 45 + has_decal))
        if rng & fm_decal_rows:
            problems.append(f"{tag}: Livery_DecalsSortOrder ids {min(rng)}-{max(rng)} overlap FM4's")
        decal_vals = []
        if has_decal:
            if not m.get("decal_name"):
                problems.append(f"{tag}: decal_id without decal_name")
            if m["decal_id"] in fm_decals:
                problems.append(f"{tag}: Livery_Decals id {m['decal_id']} is FM4's")
            if decal_file(m).lower() in fm_decal_files:
                problems.append(f"{tag}: decal file {decal_file(m)} is FM4's")
            decal_vals = [m["decal_id"]]
        for kind, vals in (("id", [m["id"]]), ("code", [m["code"].upper()]), ("base", [m["base"].lower()]),
                           ("unlock", m["unlock_ids"]), ("decal row", sorted(rng)), ("decal", decal_vals)):
            for v in vals:
                if (kind, v) in seen:
                    problems.append(f"{tag}: {kind} {v} also used by {seen[(kind, v)]}")
                seen[(kind, v)] = tag
        # string keys: free in every language of FM4's tables, and not shared with another new make
        for table, names in (("List_CarMake.str", list(m["make_names"])),
                             ("List_BadgeAndTitleUnlocks.str", [n for pair in m["unlock_names"] for n in pair]),
                             ("Livery_Decals.str", [m["decal_name"]] if m.get("decal_name") else [])):
            for n in names:
                k = strtable.key_hash(n)
                for st in fm4_tables.get(table, []):
                    if k in st.entries and st.entries[k].name.lower() != n.lower():
                        problems.append(f"{tag}: {table} key 0x{k:04X} of {n} is FM4's {st.entries[k].name}")
                        break
                if ("key " + table, k) in seen:
                    problems.append(f"{tag}: {table} key 0x{k:04X} of {n} also used by {seen[('key ' + table, k)]}")
                seen[("key " + table, k)] = tag
        if fm4_rules is not None:
            rid = rule_id(m)
            h = rule_hash(rid)
            if rid in fm4_rules:
                problems.append(f"{tag}: badge rule {rid} is FM4's ({fm4_rules[rid]})")
            clash = [r for r in fm4_rules if rule_hash(r) == h]
            if clash:
                problems.append(f"{tag}: badge rule hash {h} of {rid} equals FM4's {clash[0]}")
            if ("rule", h) in seen:
                problems.append(f"{tag}: badge rule hash {h} also used by {seen[('rule', h)]}")
            seen[("rule", h)] = tag
        log(f"  {tag}: {m['name']!r}, country {m['country']}, logos L_MAN_{m['base']}_Logo, badges "
            f"{m['unlock_ids']} (rule {rule_id(m)} = {rule_hash(rule_id(m))}), decal rows "
            f"{min(rng)}-{max(rng)}" + (f", decal {m['decal_id']} {decal_file(m)}" if has_decal else ""))
    return problems


def fm4_string_tables(fm4_dlc, names=("List_CarMake.str", "List_BadgeAndTitleUnlocks.str", "Livery_Decals.str")):
    """{table: [StrTable per language]} of FM4's newest string zip (the strings pack's base)."""
    import hzstrings
    from fzip import FZip
    z = FZip(hzstrings.fm4_string_zips(fm4_dlc)[0][1])
    out = {n: [] for n in names}
    for i in z.infos():
        t = i.filename.partition("/")[2]
        for n in names:
            if t.lower() == n.lower():
                out[n].append(strtable.StrTable(z.read(i)))
    z.close()
    return out


# ----------------------------------------------------------------------------------------------
# CLI

def fm4_base_db(args):
    """FM4's merged database without the new makes (for collision checks)."""
    import hzcar_db
    return hzcar_db.merged_db(Path(args.fm4_db), hzcar_db.default_fm4_patches()
                              if args.fm4_patches is None else args.fm4_patches)[0]


def cmd_list(args):
    for m in makes_of(load_registry(args.registry)):
        print(f"{m['id']:4} {m['code']:4} {m['name']:16} country {m['country']:3} L_MAN_{m['base']}_Logo  "
              f"badges {m.get('unlock_ids')}  art {m.get('art')}")
    return 0


def cmd_check(args):
    makes = makes_of(load_registry(args.registry))
    f = fm4_base_db(args)
    rules, files = fm4_badge_rules(args.fm4_root, args.fm4_dlc)
    print(f"FM4 badge rules: {len(rules)} in {len(files)} files")
    tables = fm4_string_tables(args.fm4_dlc)
    bases = fm4_logo_bases(args.fm4_root)
    print(f"FM4 disc logo names: {len(bases)}")
    probs = check(f, makes, tables, rules, logo_bases=bases)
    # the badge texts per language: which languages keep the template make's name
    bt = tables["List_BadgeAndTitleUnlocks.str"]
    ok = sum(1 for st in bt if all(BADGE_TEMPLATE[1] in (st.text.get(strtable.key_hash(f"IDS_UnlockTitleString_{u}")) or "")
                                   for u in BADGE_TEMPLATE[0]))
    print(f"badge texts: {ok} of {len(bt)} languages localized from FM4's {BADGE_TEMPLATE[1]} badges, the rest English")
    for p in probs:
        print("PROBLEM " + p)
    print("OK" if not probs else f"{len(probs)} problem(s)")
    return 1 if probs else 0


def cmd_art(args):
    makes = makes_of(load_registry(args.registry))
    sel = [m for m in makes if not args.codes or m["code"].upper() in {c.upper() for c in args.codes}]
    out = Path(args.out)
    for m in sel:
        print(f"make {m['id']} {m['code']} {m['name']!r}")
        for folder, img in logo_images(m).items():
            p = out / m["code"] / f"{folder}.png"
            img.save(p)
        if m.get("decal_id") is not None:
            decal_preview(decal_bytes(m)).save(out / m["code"] / "decal.png")
        print(f"  -> {out / m['code']}")
    return 0


def read_art(spec):
    """An Image from a PNG, an .xds, or `<archive.zip>::<member>.xds` (xds.read_spec); None if absent."""
    spec = str(spec)
    try:
        if spec.lower().endswith(".png"):
            return Image.load(spec) if Path(spec).is_file() else None
        x = xds.Xds(xds.read_spec(spec), spec)
    except (FileNotFoundError, KeyError, ValueError, SystemExit):
        return None
    w, h, rgba = x.decode_rgba()
    return Image(w, h, rgba)


def cmd_import_art(args):
    """Another game's logos -> the make's art folder as <folder>.png: each source is a pattern with
    {folder} (a Manufacturer_Logos* folder name); per folder the first source that has the file wins."""
    m = next((x for x in makes_of(load_registry(args.registry)) if x["code"].upper() == args.code.upper()), None)
    if not m:
        raise SystemExit(f"no make {args.code} in the registry")
    art = repo_file(m["art"])
    art.mkdir(parents=True, exist_ok=True)
    for folder, (w, h, tone, _, _) in VARIANTS.items():
        img, src = None, None
        for pattern in args.sources:
            src = pattern.replace("{folder}", folder)
            img = read_art(src)
            if img is not None and (img.w, img.h) == (w, h):
                break
            if img is not None:
                print(f"  {folder:27} {src}: {img.w}x{img.h}, not {w}x{h}")
            img = None
        if img is None:
            print(f"  {folder:27} none of the sources has it")
            continue
        note = ""
        if args.white_from_dark and tone == "white" and img.mean_luma() < 90:
            img, note = img.inverted_luma(), " (dark art made light for a white slot)"
        img.save(art / f"{folder}.png")
        print(f"  {folder:27} <- {src}{note}")
    return 0


def main():
    import hzcar_db
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--registry", default=str(REGISTRY))
        p.add_argument("--fm4-root", default=str(DATA / "extracted" / "disc1"))
        p.add_argument("--fm4-dlc", default=str(DATA / "horizon" / "fm4dlc"))
        hzcar_db.add_common(p)
    common(sub.add_parser("list"))
    common(sub.add_parser("check"))
    a = sub.add_parser("art")
    a.add_argument("codes", nargs="*")
    a.add_argument("--out", default=str(DATA / "mods" / "makes" / "_preview"))
    common(a)
    i = sub.add_parser("import-art")
    i.add_argument("code")
    i.add_argument("sources", nargs="+", help="PNG / .xds / <zip>::<member> patterns with {folder}")
    i.add_argument("--white-from-dark", action="store_true",
                   help="a dark logo in a white slot (Horizon's _SM) is made light")
    common(i)
    args = ap.parse_args()
    return {"list": cmd_list, "check": cmd_check, "art": cmd_art, "import-art": cmd_import_art}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
