#!/usr/bin/env python3
"""FM3 render objects an FM4 environment
dropped, converted for a layout pack. numpy.

    python track_models.py <track> [--only NAME ...] [--list]

For the registry's `convert_models` (scripts\\data\\fm3track.py): the FM3 objects that FM3's own layout
draws (its .pvs) near the given stretch of the lap, that FM4's environment does not have (no FM4 object of
the same name over them), minus the excluded name prefixes. Each is converted by rmb_convert on an FM4
template of the same structure (the same family name first); an object without one has its pieces regrouped
by (FM4's substitute) shader onto FM4 objects whose parts have one sub-mesh each (`merged`, rmb_convert
.convert_merged; FM4's materials and textures, FM3's lightmap). Its PVS records are prepared:

  data\\mods\\fm3tracks\\<track>\\models\\<stem>.<n>.rmb.bin     the converted objects (patch_bin numbering
                                                                after the title update's last model)
  data\\mods\\fm3tracks\\<track>\\models\\manifest.json           per object: the template, the texture
                                                                slots (the template's, the lightmap and a
                                                                different diffuse as new slots of FM3's
                                                                textures), box, instance record
  data\\mods\\fm3tracks\\<track>\\textures\\_0x<id>.bix / _B.bix  FM3's textures for those new slots (BIX0 ->
                                                                BIX1: magic and the fetch format word)

`fm3track.py build` adds them to the layout's .pvspatch and its patch_bin zip.
"""
import argparse
import json
import math
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "data"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm3track                                   # noqa: E402
import rmb_convert as rc                          # noqa: E402
import track_mesh as tm                           # noqa: E402
from fm4track import geo_points                   # noqa: E402
from fzip import FZip                             # noqa: E402

OUT = ROOT / "data" / "mods" / "fm3tracks"
NEW_TEX_BASE = 0x20000          # new texture ids: FM3's id + this (clear of the title update's patch_bin ids)


read_pvs24 = fm3track.read_pvs24


class Sources:
    def __init__(self, cfg, track):
        env = cfg["env"]
        self.env = env
        self.cache = OUT / track / "cache"
        self.z3 = FZip(fm3track.ci(cfg["fm3"], "Tracks", env, "bin.zip"))
        self.n3 = {i.filename.lower(): i for i in self.z3.infos()}
        self.z4 = FZip(fm3track.ci(fm3track.FM4_MEDIA, "tracks", env, "bin.zip"))
        self.n4 = {i.filename.lower(): i for i in self.z4.infos()}
        self.pvs3 = read_pvs24(fm3track.ci(cfg["fm3"], "Tracks", env, f"Ribbon_{cfg['base']:02d}",
                                           f"{env.lower()}_{cfg['base']:02d}.pvs").read_bytes())
        self.pvs4 = [fm3track.Pvs(fm3track.ci(fm3track.FM4_MEDIA, "tracks", env, f"Ribbon_{r:02d}",
                                               f"{env.lower()}_{r:02d}.pvs").read_bytes()) for r in (1, 2)]
        p = self.pvs4[0]
        nt = struct.unpack_from(">I", p.middle, 0)[0]
        self.tex4 = [struct.unpack_from(">IIffffI", p.middle, 4 + 28 * t) for t in range(nt)]
        self.stem3 = next(n for n in self.n3 if n.endswith(".rmb.bin")).split(".")[0]
        self.stem4 = next(n for n in self.n4 if n.endswith(".rmb.bin")).split(".")[0]

    def fm3(self, m):
        return self.z3.read(self.n3[f"{self.stem3}.{m:05d}.rmb.bin"], check=False)

    def fm4(self, m):
        return self.z4.read(self.n4[f"{self.stem4}.{m:05d}.rmb.bin"], check=False)

    def fm3_bix(self, tid):
        return (self.z3.read(self.n3[f"_0x{tid:08x}.bix"], check=False),
                self.z3.read(self.n3[f"_0x{tid:08x}_b.bix"], check=False))


def headers(z, names, stem, cache=None):
    """{model number: name, world box} of every render object of an archive (cached in `cache`)."""
    if cache and Path(cache).is_file():
        return {int(k): v for k, v in json.loads(Path(cache).read_text()).items()}
    out = {}
    for n, info in names.items():
        if n.startswith(stem + ".") and n.endswith(".rmb.bin") and n.split(".")[1].isdigit():
            d = z.read(info, check=False)
            ver, mn, mx, name = __import__("fm4track").rmb_header(d)
            out[int(n.split(".")[1])] = {"name": name, "min": mn, "max": mx}
    if cache:
        Path(cache).parent.mkdir(parents=True, exist_ok=True)
        Path(cache).write_text(json.dumps(out))
    return out


def family(name):
    return re.sub(r"_?\d+$", "", re.sub(r"_PT\d+", "", name)).lower()


def missing_objects(src, cfg, rep, track):
    """FM3 objects the FM3 layout draws (its .pvs) on the registry's stretches that FM4's environment does not
    have (fm3track.Identity: no FM4 object, title update's included, of that name over them, nor of that type
    and box), minus the excluded name prefixes. Placed objects (an instance position) are left out (their
    FM4 versions are FM4's own placements)."""
    spec = cfg["convert_models"]
    h3 = headers(src.z3, src.n3, src.stem3, src.cache / "fm3_headers.json")
    h4 = headers(src.z4, src.n4, src.stem4, src.cache / "fm4_headers.json")
    ident = fm3track.Identity(cfg, track)
    ident.converted = None            # a layout's own variant (_ribbon0_) is always tried
    seen = {m for s in src.pvs3["sections"] for m in s[1]}
    placed = {struct.unpack_from(">H", r, 0)[0] for r in src.pvs3["inst"]
              if struct.unpack_from(">3f", r, 26) != (0.0, 0.0, 0.0)}
    pts = geo_points(fm3track.ci(cfg["fm3"], "AI", "Tracks", f"{cfg['env']}_{cfg['base']:02d}.geo"))
    acc = fm3track._along(pts)
    P = np.array([(p[0], p[1]) for p in pts])
    out = []
    skipped = Counter()
    for m, o in sorted(h3.items()):
        if m not in seen or o["name"].upper().startswith(tuple(spec.get("exclude", ()))):
            continue
        cx, cz = (o["min"][0] + o["max"][0]) / 2, (o["min"][2] + o["max"][2]) / 2
        d2 = ((P[:, 0] - cx) ** 2 + (P[:, 1] + cz) ** 2)
        i = int(d2.argmin())
        s, dist = acc[i], math.sqrt(d2[i])
        rad = math.hypot(o["max"][0] - o["min"][0], o["max"][2] - o["min"][2]) / 2
        if not any(a <= s <= b for a, b in spec["stretches"]) or dist - rad > spec.get("reach", 40):
            continue
        if ident.fm4_of_fm3(m) is not None:
            continue
        if m in placed:
            skipped["placed"] += 1
            continue
        out.append((m, o["name"], round(s)))
    fm3track.log(rep, f"objects FM4 dropped on {spec['stretches']}: {len(out)} "
                      f"({dict(Counter(n.split('_')[0].upper() for _, n, _ in out))}); left out: {dict(skipped)}")
    return out, h4


def colour_luts(src, h3=None):
    """{shader: (3, 256) uint8}: FM4's re-baked vertex colour as a function of FM3's, per channel (the median
    over every vertex of the objects both games have with equal vertex counts), monotone."""
    h3 = h3 or headers(src.z3, src.n3, src.stem3, src.cache / "fm3_headers.json")
    names3 = {v["name"]: m for m, v in h3.items()}
    acc = defaultdict(lambda: [[[] for _ in range(256)] for _ in range(3)])
    for m4 in range(len(src.pvs4[0].models)):
        try:
            d4 = src.fm4(m4)
        except KeyError:
            continue
        sh = rc.shaders(d4)
        if len(set(sh)) != 1 or sh[0] not in rc.RULES or not any(f[0] == "colour" for f in rc.RULES[sh[0]][2]):
            continue
        name = tm.parse(d4)[0]["name"] if tm.parse(d4) else None
        if name not in names3:
            continue
        d3 = src.fm3(names3[name])
        try:
            P3, P4 = tm.parse(d3), tm.parse(d4)
        except ValueError:
            continue
        st3, st4, fields = rc.RULES[sh[0]]
        cf = [f for f in fields if f[0] == "colour"][0]
        for p3, p4 in zip(P3, P4):
            if p3["count"] != p4["count"] or p3["stride"] != st3 or p4["stride"] != st4:
                continue
            for i in range(p3["count"]):
                a = d3[p3["vstart"] + i * st3 + cf[2]: p3["vstart"] + i * st3 + cf[2] + 4]
                b = d4[p4["vstart"] + i * st4 + cf[1]: p4["vstart"] + i * st4 + cf[1] + 4]
                for ch in range(3):
                    acc[sh[0]][ch][a[1 + ch]].append(b[1 + ch])
    # FM4 re-baked the colours, so FM3 -> FM4 is no function of the value (a per-value median jumps about);
    # what holds is the overall level: one gain per shader, the median ratio over every channel of every
    # vertex (FM3 value over 24), the same for R, G and B so FM3's hue stays.
    luts = {}
    for shader, chans in acc.items():
        ratios = [y / x for ch in range(3) for x in range(24, 256) for y in chans[ch][x]]
        k = float(np.median(ratios)) if ratios else 1.0
        lut = np.clip(np.rint(np.arange(256) * k), 0, 255).astype(np.uint8)
        luts[shader] = np.stack([lut] * 3)
        luts[shader + ":gain"] = k
    return luts


def bix0_to_bix1(bix, bix_b):
    """FM3's BIX0 as FM4's BIX1: the same header and level layout; the magic, and the fetch constant's format
    word bits 8-14 as FM4 writes them (0x7F where FM3 has 0x01) [V]."""
    if bix[:4] == b"BIX1":
        return bix, bix_b
    if bix[:4] != b"BIX0":
        raise ValueError("not a BIX0 texture")
    fw = struct.unpack_from(">I", bix, 16)[0]
    if fw & 0x3F in (18, 20):
        # FM4's DXT1 / DXT5 textures have 0x7F there (1,198 of 1,210 on Le Mans); its single-channel ones
        # (format 59) mostly keep FM3's 0x01 (195 of 283), road surface maps among them
        fw = (fw & ~0x7F00) | 0x7F00
    return b"BIX1" + bix[4:16] + struct.pack(">I", fw) + bix[20:], bix_b


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("track", choices=list(fm3track.TRACKS))
    ap.add_argument("--only", nargs="*", help="only these object names (tests)")
    ap.add_argument("--list", action="store_true", help="list the objects and their templates only")
    ap.add_argument("--translate", nargs="*", default=[],
                    help="test: these objects as FM3's own (rmb_convert.translate_v4, FM3's textures)")
    args = ap.parse_args()
    cfg = fm3track.TRACKS[args.track]
    rep = []
    src = Sources(cfg, args.track)
    objs, h4 = missing_objects(src, cfg, rep, args.track)
    if args.only:
        objs = [o for o in objs if o[1] in set(args.only)]
    # templates by structure
    sig4 = defaultdict(list)
    for m, v in h4.items():
        if m >= len(src.pvs4[0].models):
            continue
        try:
            sig4[rc.structure(src.fm4(m))].append(m)
        except (ValueError, struct.error):
            continue
    h3 = headers(src.z3, src.n3, src.stem3, src.cache / "fm3_headers.json")
    names3 = {v["name"]: m for m, v in h3.items()}
    luts = colour_luts(src, h3)
    out_dir = OUT / args.track / "models"
    tex_dir = OUT / args.track / "textures"
    out_dir.mkdir(parents=True, exist_ok=True)
    tex_dir.mkdir(parents=True, exist_ok=True)
    first = cfg["convert_models"]["first_model"]
    manifest = {"first_model": first, "objects": [], "textures": {}}
    stats = Counter()
    parts4 = fm4_parts(src, h4)
    roads4 = road_maps(src, h4, parts4)
    def convert_one(m3, name):
        """[(template, bytes, info)] of FM3 model m3, merged_from; raises ConvertError."""
        d3 = src.fm3(m3)
        try:
            sig = rc.structure(d3)
        except (ValueError, struct.error) as e:
            raise rc.ConvertError(f"unreadable ({e})")
        cands = sorted(sig4.get(sig, []), key=lambda m: (family(h4[m]["name"]) != family(name), m))
        last = ""
        for mt in cands:
            try:
                return [(mt,) + rc.convert(d3, src.fm4(mt), cfg["env"], luts)], False
            except rc.ConvertError as e:
                last = str(e)
        # FM3's own object does not load: its materials go to FM4 objects of the same (or
        # FM4's substitute) shaders, merged per material
        try:
            res = merged(src, d3, name, h4, parts4, cfg["env"], luts)
            stats["merged"] += 1
            return res, True
        except rc.ConvertError as e:
            raise rc.ConvertError(f"no template ({len(cands)} candidates{'; ' + last if last else ''}; merged: {e})")

    for m3, name, s in objs:
        d3 = src.fm3(m3)
        if args.translate and name in args.translate:
            emit_own(src, manifest, out_dir, tex_dir, first, m3, name, s, rc.translate_v4(d3))
            stats["translated (test)"] += 1
            stats["converted"] += 1
            continue
        try:
            res, merged_from = convert_one(m3, name)
        except rc.ConvertError as e:
            stats["no template"] += 1
            fm3track.log(rep, f"  {name}: {e}")
            continue
        for mt, data, info in res:
            if args.list:
                fm3track.log(rep, f"  {s:5d} m {name} <- template {h4[mt]['name']} ({mt})")
                continue
            emit(src, h4, names3, manifest, out_dir, tex_dir, first, m3, name, s, d3, mt, data, info, roads4,
                 merged_from=merged_from or len(res) > 1)
            stats["objects"] += 1
        stats["converted"] += 1

    # placed objects (instances with a position: tyre walls, parked cars, barricades, ...) FM3's layout draws and
    # FM4 lacks at that place: an FM4 instance of FM4's model of that name, or of the converted FM3 model
    placed = missing_placed(src, cfg, args.track, rep)
    model_of = {}
    manifest["placed"] = []
    for e in placed:
        m3, name = e["fm3_model"], e["name"]
        if m3 not in model_of:
            if e["fm4_model"] is not None:
                model_of[m3] = (e["fm4_model"], False)
            elif args.list:
                model_of[m3] = None
            else:
                try:
                    res, merged_from = convert_one(m3, name)
                except rc.ConvertError as err:
                    stats["placed: no template"] += 1
                    fm3track.log(rep, f"  placed {name}: {err}")
                    model_of[m3] = None
                    continue
                if len(res) != 1:
                    stats["placed: needs several FM4 objects (left out)"] += 1
                    fm3track.log(rep, f"  placed {name}: {len(res)} FM4 objects, left out")
                    model_of[m3] = None
                    continue
                mt, data, info = res[0]
                n = emit(src, h4, names3, manifest, out_dir, tex_dir, first, m3, name, -1, src.fm3(m3), mt, data, info,
                         roads4, merged_from=merged_from, placed=True)
                model_of[m3] = (n, True)
                stats["placed models converted"] += 1
        if model_of.get(m3) is None:
            continue
        e["model"], e["converted"] = model_of[m3]
        manifest["placed"].append(e)
    stats["placed instances"] = len(manifest["placed"])

    # FM4 objects whose streamed lightmap file FM4 never shipped (fm3track.Identity.stripped: undrawn in game): FM3's
    # lightmap of the same object takes the slot on this layout (FM4 kept FM3's lightmap coordinates: equal at
    # every shared vertex position)
    ident = fm3track.Identity(cfg, args.track)
    ident.converted = {o["fm3_model"] for o in manifest["objects"]}
    m3of = {}
    for m3 in sorted(ident.h3):
        m4 = ident.fm4_of_fm3(m3)
        if m4 is not None:
            m3of.setdefault(m4, m3)
    manifest["lightmaps"] = []
    done = set()
    for m4 in sorted(ident.stripped):
        m3 = m3of.get(m4)
        if m3 is None or m3 >= len(src.pvs3["models"]):
            continue
        lm3 = [src.pvs3["tex"][t][0] for t in src.pvs3["models"][m3][0] if src.pvs3["tex"][t][6] == 12]
        for t in src.pvs4[0].models[m4][0]:
            if src.tex4[t][6] != 12 or t in done or not lm3:
                continue
            tid = NEW_TEX_BASE + lm3[0]
            try:
                bix, bix_b = bix0_to_bix1(*src.fm3_bix(lm3[0]))
            except KeyError:
                continue
            (tex_dir / f"_0x{tid:08x}.bix").write_bytes(bix)
            (tex_dir / f"_0x{tid:08x}_B.bix").write_bytes(bix_b)
            manifest["lightmaps"].append({"slot": t, "tid": tid, "fm4_model": m4, "name": ident.h4[m4]["name"],
                                          "fm3_model": m3})
            done.add(t)
    stats["FM3 lightmaps for FM4 objects without one"] = len(manifest["lightmaps"])
    fm3track.log(rep, f"converted {stats['converted']}, {dict(stats)}; new textures {len(manifest['textures'])}")
    if not args.list:
        manifest["textures"] = {str(k): v for k, v in manifest["textures"].items()}
        (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=1))
        (out_dir / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    return 0


def fm4_parts(src, h4):
    """{FM4 model: [material shader per part]} for the objects whose parts have one sub-mesh each (cached)."""
    cache = src.cache / "fm4_parts.json"
    if cache.is_file():
        return {int(k): v for k, v in json.loads(cache.read_text()).items()}
    out = {}
    for m in h4:
        if m >= len(src.pvs4[0].models):
            continue
        try:
            d = src.fm4(m)
            P = tm.parse(d)
            M, _, _ = rc.materials(d)
        except (KeyError, ValueError, struct.error):
            continue
        if all(len(p["subs"]) == 1 and p["subs"][0]["mat_index"] < len(M) for p in P):
            out[m] = [M[p["subs"][0]["mat_index"]]["shader"] for p in P]
    cache.write_text(json.dumps(out))
    return out


def road_maps(src, h4, parts4):
    """[(centre x, centre z, slot)] of FM4's road pieces: the slot their road shader samples as its surface map
    (sampler 1)."""
    out = []
    for m, sh in parts4.items():
        if sh != ["road_blnd_2"]:
            continue
        M, _, _ = rc.materials(src.fm4(m))
        tl = src.pvs4[0].models[m][0]
        v = h4[m]
        out.append(((v["min"][0] + v["max"][0]) / 2, (v["min"][2] + v["max"][2]) / 2, tl[M[0]["samplers"][1]]))
    return out


def merged(src, d3, name, h4, parts4, env, luts):
    """[(template, bytes, info)]: FM3 object `d3` as FM4 objects whose parts have one sub-mesh each: its pieces
    (part, sub-mesh) grouped by target shader (rmb_convert.target), each group one template part; templates
    picked greedily (most groups covered, fewest unused parts, same family, lowest number); an unused
    template part draws a degenerate triangle."""
    P3 = tm.parse(d3)
    M3, _, _ = rc.materials(d3)
    groups = defaultdict(list)
    for pi, p in enumerate(P3):
        for si, s in enumerate(p["subs"]):
            t, key = rc.target(M3[s["mat_index"]]["shader"])
            if key not in rc.RULES:
                raise rc.ConvertError(f"no vertex rule for {key}")
            groups[t].append((pi, si))
    out = []
    left = set(groups)
    while left:
        cands = []
        for m, sh in parts4.items():
            if len(set(sh)) != len(sh):
                continue
            cover = left & set(sh)
            if cover:
                cands.append(((-len(cover), len(sh) - len(cover), family(h4[m]["name"]) != family(name), m), m, sh))
        last = "none"
        for _, m, sh in sorted(cands)[:200]:
            assign = [groups[x] if x in left else [] for x in sh]
            try:
                data, info = rc.convert_merged(d3, src.fm4(m), assign, env, luts)
            except rc.ConvertError as e:     # e.g. a tail whose patches would be ambiguous
                last = str(e)
                continue
            out.append((m, data, info))
            left -= set(sh)
            break
        else:
            raise rc.ConvertError(f"no FM4 object draws {sorted(left)} (last: {last})")
    return out


def emit(src, h4, names3, manifest, out_dir, tex_dir, first, m3, name, s, d3, mt, data, info, roads4, merged_from,
         placed=False):
    """Write one converted object and its manifest entry (texture slots, box, instance)."""
    n = first + len(manifest["objects"])
    fn = f"{src.stem4}.{n:05d}.rmb.bin"
    (out_dir / fn).write_bytes(data)
    # texture slots: the template's, FM3's lightmap and (when FM3's differs) diffuse as new slots
    tl4, ot4, _mat, _ext = src.pvs4[0].models[mt]
    tl3 = src.pvs3["models"][m3][0]
    t3 = [src.pvs3["tex"][t] for t in tl3]
    slots = []
    # FM3's diffuse against the template's own FM3 version's: the same texture id means the same picture.
    # Not for merged objects (the template's materials, FM4's textures) nor for roads: FM3's surface map
    # draws as light streaks in FM4's road shader, and FM4 keeps only a small resident of its own maps on
    # this stretch, so a road takes the map of the nearest FM4 road piece [V]
    m3t = names3.get(h4[mt]["name"])
    d3_own = [x[0] for x in t3 if x[6] == 4]
    d3_tmpl = [src.pvs3["tex"][t][0] for t in src.pvs3["models"][m3t][0] if src.pvs3["tex"][t][6] == 4] \
        if m3t is not None and m3t < len(src.pvs3["models"]) else []
    diffuse_new = bool(d3_own) and d3_own[:1] != d3_tmpl[:1] and not merged_from
    road_slot = None
    MT, _, _ = rc.materials(data)
    if [m["shader"] for m in MT] == ["road_blnd_2"]:
        diffuse_new = False
        v = headers_box(d3)
        road_slot = min(roads4, key=lambda r: (r[0] - v[0]) ** 2 + (r[1] - v[1]) ** 2)[2]
        road_at = MT[0]["samplers"][1]
    done_diffuse = False
    for i, t in enumerate(tl4):
        kind = src.tex4[t][6]
        new = None
        if road_slot is not None and i == road_at:
            slots.append(road_slot)
            continue
        if kind in (9, 12):
            lm3 = [x for x in t3 if x[6] == 12]
            if lm3:
                new = {"fm3_id": lm3[0][0], "kind": 12, "like": t}
        elif kind == 4 and diffuse_new and not done_diffuse:
            new = {"fm3_id": d3_own[0], "kind": 4, "like": t}
            done_diffuse = True
        if new:
            tid = NEW_TEX_BASE + new["fm3_id"]
            if tid not in manifest["textures"]:
                try:
                    bix, bix_b = bix0_to_bix1(*src.fm3_bix(new["fm3_id"]))
                except KeyError:
                    slots.append(t)
                    continue
                (tex_dir / f"_0x{tid:08x}.bix").write_bytes(bix)
                (tex_dir / f"_0x{tid:08x}_B.bix").write_bytes(bix_b)
                manifest["textures"][tid] = {"like": t, "kind": new["kind"], "fm3_id": new["fm3_id"]}
            slots.append({"new": tid})
        else:
            slots.append(t)
    # box: axis-aligned, from the converted object's vertices
    lo, hi = [], []
    for p in tm.parse(data):
        pos = tm.positions(data, p)
        lo.append(pos.min(0))
        hi.append(pos.max(0))
    lo, hi = np.min(lo, 0), np.max(hi, 0)
    c, e = (lo + hi) / 2, (hi - lo) / 2
    mat = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, float(c[0]), float(c[1]), float(c[2]), 1.0]
    # the template's instance record, unless it places its model (a world position: our vertices are in world
    # space already, the template's transform would move the object to the template's place)
    ext = [float(e[0]), float(e[1]), float(e[2]), 0.0]
    if placed:
        # a placed model (its own frame; the instances place it): FM3's model record box
        _tl, _ot, mat3, ext3 = src.pvs3["models"][m3]
        mat, ext, inst = list(mat3), list(ext3), None
    else:
        inst = next((p.instances[i] for p in src.pvs4 for i in range(len(p.instances)) if p.inst_model(i) == mt), None)
        if inst is None or struct.unpack_from(">3f", inst, 38) != (0.0, 0.0, 0.0):
            inst = next(p.instances[i] for p in src.pvs4 for i in range(len(p.instances))
                        if struct.unpack_from(">3f", p.instances[i], 38) == (0.0, 0.0, 0.0))
    manifest["objects"].append({"model": n, "file": fn, "name": name, "fm3_model": m3, "lap_m": s,
                                "template": mt, "template_name": h4[mt]["name"], "tex": slots,
                                "other": list(ot4), "mat": mat, "ext": ext,
                                "inst": inst.hex() if inst else None, "placed": placed,
                                "patches": info, "merged": bool(merged_from)})
    return n


def missing_placed(src, cfg, track, rep):
    """FM3's placed instances (a position in the record) its layout's .pvs lists, without an FM4 instance of that
    name at that place (0.1 m); not the excluded prefixes. [{fm3_model, name, rec (FM3's 56 bytes, hex), key,
    fm4_model (FM4's model of that name, else None)}]."""
    spec = cfg["convert_models"]
    ident = fm3track.Identity(cfg, track)
    have = set()
    for p in src.pvs4:
        for i, r in enumerate(p.instances):
            x, y, z = struct.unpack_from(">3f", r, 38)
            if (x, y, z) != (0.0, 0.0, 0.0):
                have.add((ident.h4.get(p.inst_model(i), {}).get("name"), round(x, 1), round(y, 1), round(z, 1)))
    seen = sorted({i for s in src.pvs3["sections"] for i in s[0]})
    out, st = [], Counter()
    for i in seen:
        r = src.pvs3["inst"][i]
        m3 = struct.unpack_from(">H", r, 0)[0]
        x, y, z = struct.unpack_from(">3f", r, 26)
        if (x, y, z) == (0.0, 0.0, 0.0):
            continue
        name = ident.h3.get(m3, {}).get("name")
        if not name or name.upper().startswith(tuple(spec.get("exclude", ()))):
            continue
        key = (name, round(x, 1), round(y, 1), round(z, 1))
        if key in have:
            continue
        m4 = next((m for m in ident.by_name.get(name, [])), None)
        out.append({"fm3_model": m3, "name": name, "rec": r.hex(), "key": ["p", *key], "fm4_model": m4})
        st["FM4's model" if m4 is not None else "FM3's model converted"] += 1
    fm3track.log(rep, f"placed instances FM3's layout draws that FM4 lacks: {len(out)} ({dict(st)})")
    return out


def emit_own(src, manifest, out_dir, tex_dir, first, m3, name, s, data):
    """An FM3 object as its own (translated) bytes: its own texture slot list, every FM3 texture a new slot (the
    record of an FM4 slot of the same kind, for its atlas fallback); an unplaced instance."""
    like = {4: 342, 12: 2705, 20: 293, 9: 2611, 0: 123, 1: 124, 8: 123}
    n = first + len(manifest["objects"])
    fn = f"{src.stem4}.{n:05d}.rmb.bin"
    (out_dir / fn).write_bytes(data)
    slots = []
    for t in src.pvs3["models"][m3][0]:
        tid3, kind = src.pvs3["tex"][t][0], src.pvs3["tex"][t][6]
        tid = NEW_TEX_BASE + tid3
        if tid not in manifest["textures"]:
            try:
                bix, bix_b = bix0_to_bix1(*src.fm3_bix(tid3))
            except KeyError:
                # an atlas-only lightmap (kind 9) or a CAFF single texture (kind 8): FM3's atlas / .bin files are
                # not in this environment; an FM4 slot of the same kind stands in (test only)
                slots.append(like.get(kind, 342))
                continue
            (tex_dir / f"_0x{tid:08x}.bix").write_bytes(bix)
            (tex_dir / f"_0x{tid:08x}_B.bix").write_bytes(bix_b)
            manifest["textures"][tid] = {"like": like.get(kind, 342), "kind": kind if kind != 9 else 12, "fm3_id": tid3}
        slots.append({"new": tid})
    lo, hi = [], []
    for p in tm.parse(data):
        pos = tm.positions(data, p)
        lo.append(pos.min(0))
        hi.append(pos.max(0))
    lo, hi = np.min(lo, 0), np.max(hi, 0)
    c, e = (lo + hi) / 2, (hi - lo) / 2
    inst = next(p.instances[i] for p in src.pvs4 for i in range(len(p.instances))
                if struct.unpack_from(">3f", p.instances[i], 38) == (0.0, 0.0, 0.0))
    manifest["objects"].append({"model": n, "file": fn, "name": name, "fm3_model": m3, "lap_m": s, "template": None,
                                "template_name": "FM3's own (translated)", "tex": slots,
                                # the model's shaders: indices into the .pvs's shader names, FM3's -> FM4's list
                                "other": [src.pvs4[0].shaders.index(src.pvs3["shaders"][i])
                                          for i in src.pvs3["models"][m3][1]],
                                "mat": [1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0, float(c[0]), float(c[1]), float(c[2]), 1.0],
                                "ext": [float(e[0]), float(e[1]), float(e[2]), 0.0], "inst": inst.hex(), "patches": {}})


def headers_box(d):
    """(centre x, centre z) of a render object's header box."""
    mn, mx = struct.unpack_from(">3f", d, 4), struct.unpack_from(">3f", d, 20)
    return (mn[0] + mx[0]) / 2, (mn[2] + mx[2]) / 2


if __name__ == "__main__":
    sys.exit(main())