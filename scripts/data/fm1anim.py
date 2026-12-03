#!/usr/bin/env python3
"""Forza Motorsport 1 (original Xbox) track animations and lit-surface classes: reader for the player's own disc files.

    python fm1anim.py anims  <Mega.ca2> <track>            the track's TextureAnimation files: texture, frames, kind
    python fm1anim.py bind   <Mega.ca2> <xb2> <track>      each animation bound to its mesh: material, size, centre
    python fm1anim.py shaders <xb2>                        meshes per FM1 shader id (the material word's low byte)
    python fm1anim.py lit    <xb2>                         the surfaces that read as lit: glow layers, lit signs,
                                                           animated signs, window interiors, glass facades

Derived facts only; stdlib only; reads through scripts\\data\\fm1track.py.

  * `tracks\\<track>\\animations\\<mesh name>.xml` in `Mega.ca2` is a `TextureAnimation`: the texture resource and
    `Keyframe Time / Origin / Scale / Rotation / Offset / Color / Flags`.  The file name is the mesh it moves; the
    mesh is a class-23 (0x17) record in the track pack.  A keyframe is a texture-matrix state: uv' = (uv - Origin)
    * Scale + Origin + Offset (Rotation in degrees about Origin).  `Flags` is a per-component interpolation mask:
    bit 3 (8) = the Offset is interpolated (a smooth scroll), 0 = every component holds until the next key (a
    step: the frame flip of a sprite sheet), 255 / 240 = more components interpolated [I from the 22 Tokyo files].
  * The material word's low byte is the shader id.  The names are the engine's own mesh-shader list in `Forza.xbe`
    (the table of name / id pairs in .data), ids 0-26; see SHADERS.
"""
import argparse
import collections
import math
import re
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm1track as f1  # noqa: E402

# the mesh-shader names of Forza.xbe's table, by id [V: the pointer / id pairs in .data, and the 22 / 46 / 195 / 485 + 527 /
# 2,588 meshes each id has in Tokyo: SingleTexLightmap is the common lit surface, WorldGlass the window facades,
# Glow the self-lit signs, AnimatedGlow the 22 animated signs]
SHADERS = {0: "DiffuseColor", 1: "SingleTex", 2: "TopBottom", 3: "TerrainBlend", 4: "CarDiffuseColor", 5: "CarSingleTex",
           6: "SingleTexLightmap", 7: "DiffuseColorLightmap", 8: "TopBottomLightmap", 9: "TerrainBlendLightmap",
           10: "NewTrack", 11: "NewTrackLines", 12: "SplineShader", 13: "WorldDamage", 14: "WorldGlass", 15: "Glow",
           16: "Sky", 17: "Tree", 18: "GlowLightmap", 19: "Crowd", 20: "ColorMask", 21: "SimpleFront",
           22: "AnimatedSingleTex", 23: "AnimatedGlow", 24: "AnimatedGlowLightmap", 25: "Edge", 26: "TreeColor"}

INTERIOR = re.compile(r"(interior|_int$|_ints?$|int$|intwin|_int\d|int_)", re.I)


def shader_of(m):
    return m.material & 0xFF


# -- texture animations ----------------------------------------------------------------------------------------
class Key:
    def __init__(self, el):
        a = el.attrib
        self.time = float(a["Time"])
        self.origin = tuple(float(x) for x in a["Origin"].split(","))
        self.scale = tuple(float(x) for x in a["Scale"].split(","))
        self.rotation = float(a["Rotation"])
        self.offset = tuple(float(x) for x in a["Offset"].split(","))
        self.color = tuple(int(x) for x in a["Color"].split(","))
        self.flags = int(a["Flags"])

    def window(self):
        """(u0, v0, u1, v1): the part of the texture the key shows (the unit square through the key's matrix,
        rotation ignored): uv' = (uv - origin) * scale + origin + offset."""
        pts = [((u - self.origin[0]) * self.scale[0] + self.origin[0] + self.offset[0],
                (v - self.origin[1]) * self.scale[1] + self.origin[1] + self.offset[1]) for u in (0.0, 1.0) for v in (0.0, 1.0)]
        return (min(p[0] for p in pts), min(p[1] for p in pts), max(p[0] for p in pts), max(p[1] for p in pts))


class Anim:
    def __init__(self, name, text):
        root = ET.fromstring(text.strip())
        self.mesh = name                                  # the mesh's name = the file name
        self.resource = root.find("Texture").attrib["Resource"]
        an = root.find("Animation")
        self.frames = int(an.attrib["NumFrames"])
        self.keys = [Key(k) for k in an.findall("Keyframe")]

    @property
    def duration(self):
        return self.keys[-1].time

    def kind(self):
        """'flipbook' (offsets hold until the next key, flags 0 / 240), 'scroll' (the offset is interpolated, flag 8),
        'sweep' (everything interpolated, 255) or 'tint' (a coloured key)."""
        fl = {k.flags for k in self.keys}
        if any(k.color != (255, 255, 255, 255) for k in self.keys):
            return "scroll-tint" if 8 in fl else "tint"
        if fl <= {0, 240}:
            return "flipbook"
        if fl == {8}:
            return "scroll"
        return "sweep"

    def state(self, t):
        """(origin, scale, rotation, offset, colour) at time `t` (s; the track loops over its duration). A component
        holds the earlier key's value until the next key unless the LATER key's flags interpolate it: bit 3 the offset,
        bits 0 / 1 / 2 scale / rotation / origin, bits 4-7 the colour [I: only the offset bit changes a picture in
        Tokyo; the later key's flags make s4_r2_b's two offset runs one even scroll, the earlier key's a 4.7 s stop]."""
        d = self.duration
        t = t % d if d > 0 else 0.0
        i = max(k for k, q in enumerate(self.keys) if q.time <= t)
        a = self.keys[i]
        if i + 1 == len(self.keys):
            return a.origin, a.scale, a.rotation, a.offset, a.color
        b = self.keys[i + 1]
        f = (t - a.time) / (b.time - a.time) if b.time > a.time else 0.0

        def mix(x, y, on):
            return tuple(p + (q - p) * f for p, q in zip(x, y)) if on else x
        return (mix(a.origin, b.origin, b.flags & 4), mix(a.scale, b.scale, b.flags & 1),
                mix((a.rotation,), (b.rotation,), b.flags & 2)[0], mix(a.offset, b.offset, b.flags & 8),
                mix(a.color, b.color, b.flags & 0xF0))

    def states(self):
        """The distinct windows the keys show, in order of first appearance."""
        seen, out = set(), []
        for k in self.keys:
            w = tuple(round(x, 4) for x in k.window())
            if w not in seen:
                seen.add(w)
                out.append((k.time, w))
        return out


def apply_state(state, u, v):
    """The texture coordinates FM1 samples for mesh uv (u, v) in `state` (Anim.state; floats or numpy arrays):
    uv' = R * ((uv - origin) * scale) + origin + offset."""
    (ox, oy), (sx, sy), rot, (fx, fy), _colour = state
    x, y = (u - ox) * sx, (v - oy) * sy
    if rot:
        c, s = math.cos(math.radians(rot)), math.sin(math.radians(rot))
        x, y = x * c - y * s, x * s + y * c
    return x + ox + fx, y + oy + fy


def read_anims(mega, track):
    pre = f"tracks\\{track.lower()}\\animations\\"
    out = []
    for e in mega.entries:
        if e["name"].lower().startswith(pre):
            out.append(Anim(e["name"][len(pre):].rsplit(".", 1)[0], mega.data(e).decode("latin-1")))
    return out


def mesh_box(m):
    vb, s, idx = m.blocks()
    ps = [struct.unpack_from("<3f", vb, k * s) for k in range(len(vb) // s)]
    lo = [min(p[k] for p in ps) for k in range(3)]
    hi = [max(p[k] for p in ps) for k in range(3)]
    return lo, hi


# -- commands --------------------------------------------------------------------------------------------------
def cmd_anims(a):
    mega = f1.Archive(a.mega)
    rows = read_anims(mega, a.track)
    print(f"{len(rows)} TextureAnimation files for {a.track}")
    for an in sorted(rows, key=lambda r: r.mesh):
        print(f"{an.mesh:28s} {an.kind():11s} frames {an.frames:3d} keys {len(an.keys):3d} {an.duration:6.2f} s  "
              f"{len(an.states()):3d} states  {an.resource.split('__')[-1]}")


def cmd_bind(a):
    mega = f1.Archive(a.mega)
    arc = f1.Archive(a.xb2)
    meshes = f1.read_model(arc)
    byname = collections.defaultdict(list)
    for m in meshes:
        byname[m.name].append(m)
    for an in sorted(read_anims(mega, a.track), key=lambda r: r.mesh):
        ms = byname.get(an.mesh, [])
        if not ms:
            print(f"{an.mesh}: no mesh of that name")
            continue
        for m in ms:
            lo, hi = mesh_box(m)
            ext = [hi[k] - lo[k] for k in range(3)]
            print(f"{an.mesh:28s} shader {SHADERS.get(shader_of(m), shader_of(m))} {an.kind():10s} "
                  f"size {ext[0]:5.1f} x {ext[1]:4.1f} x {ext[2]:5.1f} m  centre "
                  f"({(lo[0] + hi[0]) / 2:7.1f}, {(lo[1] + hi[1]) / 2:5.1f}, {(lo[2] + hi[2]) / 2:7.1f})")


def cmd_shaders(a):
    arc = f1.Archive(a.xb2)
    c = collections.Counter(shader_of(m) for m in f1.read_model(arc))
    for k, v in sorted(c.items()):
        print(f"{k:3d} 0x{k:02x} {SHADERS.get(k, '?'):22s} {v:6d} meshes")


def cmd_lit(a):
    arc = f1.Archive(a.xb2)
    meshes = f1.read_model(arc)
    groups = collections.OrderedDict((k, []) for k in ("glow-named texture", "Glow (lit signs)", "GlowLightmap",
                                                       "AnimatedGlow", "window interiors", "WorldGlass facades"))
    for m in meshes:
        dn = arc.entries[m.diffuse]["name"] if m.diffuse is not None else ""
        sh = shader_of(m)
        if "glow" in dn:
            groups["glow-named texture"].append(m)
        if sh == 15:
            groups["Glow (lit signs)"].append(m)
        if sh == 18:
            groups["GlowLightmap"].append(m)
        if sh == 23:
            groups["AnimatedGlow"].append(m)
        if INTERIOR.search(m.name) and sh in (1, 6, 14, 15):
            groups["window interiors"].append(m)
        if sh == 14:
            groups["WorldGlass facades"].append(m)
    for k, ms in groups.items():
        tex = {m.diffuse for m in ms if m.diffuse is not None}
        print(f"{k:22s} {len(ms):5d} meshes, {len(tex):4d} diffuse textures")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    for name, fn, args in (("anims", cmd_anims, ["mega", "track"]), ("bind", cmd_bind, ["mega", "xb2", "track"]),
                           ("shaders", cmd_shaders, ["xb2"]), ("lit", cmd_lit, ["xb2"])):
        p = sp.add_parser(name)
        for x in args:
            p.add_argument(x)
        p.set_defaults(func=fn)
    a = ap.parse_args()
    return a.func(a) or 0


if __name__ == "__main__":
    sys.exit(main())
