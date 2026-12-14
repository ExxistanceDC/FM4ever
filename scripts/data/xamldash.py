#!/usr/bin/env python3
"""Forza Motorsport (2023) dash pages (UI\\<MediaName>.xaml) as FM4 dash scenes.

FM2023 draws a car's cluster screen from a WPF-style XAML page: a 1280 x 720 Canvas of Rectangles, Images and
FastTextBlocks with render transforms, storyboards of keyframes, StoryboardControllers that seek a storyboard by a
dash value ({Binding Tach}: rpm / MaxRpm, {Binding Fuel} ...) and a DigitalGaugeConfig.  FM4 draws the cluster
from an Anark scene (anark.py).  This converts one into the other:

  page                          FM4 scene
  Canvas (LayoutRoot 1280x720)   group; the page's canvas is the scene's canvas (same size, centred, y up)
  Rectangle / Image              FM4's rectangle model, plain colour / textured (the swatchbin as a DXT5 .xds)
  FastTextBlock {Binding X}      text node bound to the UIContract's TEXT_* variable (font DG1..5 / Moire -> dgN),
                                 the same em (FM4 size = FontSize x 3/4) and baseline as FM2023's line
  storyboard seeked by binding   a component bound to CONTROL_PROGRESS_BAR_* (its PROGRESS slide, 0..1000 ms =
                                 the seek percentage; LONG_MAX_TACH = MaxRpm ...), every element the storyboards
                                 animate inside it, keyframes as tracks: RotateTransform.Angle -> rotation,
                                 Scale / Translate / Width / Height / Canvas.Left / Top -> scale / position / pivot,
                                 Opacity, Visibility -> opacity, Fill colour -> the material's diffuse
  draw order                     document order -> z (later = nearer)

  ed:Arc (arcs, per car)        a ring of short rectangles round the arc, each shown while the arc covers it (an
                                 EndAngle the tach drives sweeps the ring); a concentric Ellipse drawn over it as its
                                 mask sets the ring's inner edge (Converter.arc_segments)

Not converted (reported): Path / Ellipse / Arc shapes, gradients, opacity masks, skew (the italic speed and gear
texts stand upright), storyboards nobody seeks (start-up mask, the looping shift-light flash), animated text colour
or size.

    python xamldash.py info <car zip | page.xaml>
    python xamldash.py build <MediaName> <out folder> [--fm2023 <install>]
    python xamldash.py survey [--fm2023 <install>]       convert every FM2023 page (in memory) and count what
                                                         converts and what is left out

Stdlib only.  The FM2023 install is read in place, read-only.
"""
import argparse
import math
import os
import re
import sys
import xml.etree.ElementTree as ET
from collections import Counter, OrderedDict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import anark  # noqa: E402

# Forza Motorsport (2023)'s install for a run by hand: the FM4_FM2023 environment variable, else none (--fm2023 needed)
DEFAULT_FM2023 = Path(os.environ["FM4_FM2023"]) if os.environ.get("FM4_FM2023") else None


class PageError(Exception):
    pass


# FM2023 binding -> FM4 contract variable
TEXT_BINDINGS = {"speed": "TEXT_SPEED", "gear": "TEXT_GEAR", "time": "TEXT_CLOCK", "clock": "TEXT_CLOCK",
                 "odometer": "TEXT_ODOMETER", "odomenter": "TEXT_ODOMETER", "tripmeter": "TEXT_TRIPMETER",
                 "externaltemp": "TEXT_EXTERNAL_TEMP", "externatemp": "TEXT_EXTERNAL_TEMP",
                 "extermal": "TEXT_EXTERNAL_TEMP", "curlaptime": "TEXT_CURRENT_LAP_TIME",
                 "lastlaptime": "TEXT_LAST_LAP_TIME", "bestlaptime": "TEXT_BEST_LAP_TIME",
                 "fastestlaptime": "TEXT_BEST_LAP_TIME", "fueltext": "TEXT_FUEL", "fuel": "TEXT_FUEL",
                 "tachtext": "TEXT_TACH", "gacceltext": "TEXT_G_ACCEL", "boosttext": "TEXT_BOOST", "boost": "TEXT_BOOST",
                 "lapmin": "TEXT_CURRENT_LAP", "currentlap": "TEXT_CURRENT_LAP", "lapmax": "TEXT_MAX_LAPS",
                 "curplace": "TEXT_RACE_POSITION", "maxplaces": "TEXT_MAX_RACE_POSITION"}
SEEK_BINDINGS = {"tach": "CONTROL_PROGRESS_BAR_TACH", "fuel": "CONTROL_PROGRESS_BAR_FUEL",
                 "analogspeed": "CONTROL_PROGRESS_BAR_SPEED", "boostanim": "CONTROL_PROGRESS_BAR_BOOST",
                 "gaccelx": "CONTROL_PROGRESS_BAR_G_ACCEL_X", "gaccely": "CONTROL_PROGRESS_BAR_G_ACCEL_Y",
                 "analoggear": "CONTROL_PROGRESS_BAR_GEAR", "tachmem": "CONTROL_PROGRESS_BAR_TACH_MEMORY"}
# FM2023 font family -> FM4 dash font (fontmap.xml families; Moire is FM4's dg3_moire, the rest by name)
FONTS = {"dg1_arial": "dg1", "dg1_arialbold": "dg1", "arial": "dg1", "century gothic": "dg1", "dg2_lcd": "dg2",
         "moire": "dg3", "dg4_pf_ronda_seven": "dg4", "dg5_quartzms": "dg5"}
NAMED_COLOURS = {"black": (0, 0, 0, 255), "white": (255, 255, 255, 255), "transparent": (0, 0, 0, 0),
                 "red": (255, 0, 0, 255), "green": (0, 128, 0, 255), "blue": (0, 0, 255, 255),
                 "yellow": (255, 255, 0, 255), "orange": (255, 165, 0, 255), "gray": (128, 128, 128, 255),
                 "grey": (128, 128, 128, 255), "lime": (0, 255, 0, 255)}
PROGRESS_END = 1000          # ms: FM2023's seek storyboards are authored on a 1 s timeline [I: the NSX's end at 1 s]
TEXT_POINTS = 0.75           # FM4 text size per FM2023 FontSize: FM2023's em is the FontSize in canvas units, FM4's
                             # is size x 4/3 (anark.TEXT_EM)


def text_line(font, size):
    """(line height, baseline below the line's top) of an FM2023 text line in canvas units: the font's ascent +
    descent + gap and its ascent, times the FontSize [I: the NSX's speed baseline lands on its printed 'mph']."""
    asc, desc, gap, _, upm = anark.FONT_METRICS[font]
    return (asc + desc + gap) / upm * size, asc / upm * size


def local(tag):
    return tag.rsplit("}", 1)[-1]


def attr(e, name, default=None):
    for k, v in e.attrib.items():
        k = local(k)
        if k == name or k.endswith("." + name):
            return v
    return default


def fnum(v, default=0.0):
    try:
        return float(v)
    except (TypeError, ValueError):
        return default


def colour(v):
    """'#AARRGGBB' / '#RRGGBB' / a name -> (r, g, b, a) or None"""
    if v is None:
        return None
    v = v.strip()
    if v.lower() in NAMED_COLOURS:
        return NAMED_COLOURS[v.lower()]
    m = re.fullmatch(r"#([0-9a-fA-F]{6}|[0-9a-fA-F]{8})", v)
    if not m:
        return None
    h = m.group(1)
    if len(h) == 6:
        h = "FF" + h
    return (int(h[2:4], 16), int(h[4:6], 16), int(h[6:8], 16), int(h[0:2], 16))


def keytime(v):
    """'0:0:0.5' / '0' -> seconds"""
    if v is None:
        return 0.0
    parts = v.split(":")
    s = 0.0
    for p in parts:
        s = s * 60 + fnum(p)
    return s


# ----------------------------------------------------------------------------------------------
# The page

class XNode:
    def __init__(self, kind, e, parent):
        self.kind, self.e, self.parent = kind, e, parent
        self.name = attr(e, "Name") or ""
        self.children = []
        self.left, self.top = fnum(attr(e, "Left")), fnum(attr(e, "Top"))
        self.width, self.height = fnum(attr(e, "Width"), None), fnum(attr(e, "Height"), None)
        o = (attr(e, "RenderTransformOrigin") or "0,0").split(",")
        self.origin = (fnum(o[0]), fnum(o[1]) if len(o) > 1 else 0.0)
        self.xf = {"sx": 1.0, "sy": 1.0, "skx": 0.0, "sky": 0.0, "angle": 0.0, "tx": 0.0, "ty": 0.0}
        self.opacity = fnum(attr(e, "Opacity"), 1.0)
        self.visible = (attr(e, "Visibility") or "Visible") == "Visible"
        self.fill = None
        self.source = None
        self.text = None
        self.anims = []          # (binding, Anim)
        self.read_transform()

    def read_transform(self):
        for child in self.e:
            if not local(child.tag).endswith(".RenderTransform"):
                continue
            for t in child.iter():
                tag = local(t.tag)
                if tag == "ScaleTransform":
                    self.xf["sx"], self.xf["sy"] = fnum(attr(t, "ScaleX"), 1.0), fnum(attr(t, "ScaleY"), 1.0)
                elif tag == "SkewTransform":
                    self.xf["skx"], self.xf["sky"] = fnum(attr(t, "AngleX")), fnum(attr(t, "AngleY"))
                elif tag == "RotateTransform":
                    self.xf["angle"] = fnum(attr(t, "Angle"))
                elif tag == "TranslateTransform":
                    self.xf["tx"], self.xf["ty"] = fnum(attr(t, "X")), fnum(attr(t, "Y"))

    def walk(self):
        yield self
        for c in self.children:
            yield from c.walk()

    def base(self, prop):
        if prop in self.xf:
            return self.xf[prop]
        if prop.startswith("pt"):
            return self.points[int(prop[2:])]
        if prop == "endangle":
            return self.arc["end"]
        return {"opacity": self.opacity, "visible": 1.0 if self.visible else 0.0, "width": self.width,
                "height": self.height, "left": self.left, "top": self.top, "fill": self.fill}.get(prop)


class Anim:
    """One animated property: keys [(t seconds, value, discrete)]"""

    def __init__(self, target, prop, keys):
        self.target, self.prop, self.keys = target, prop, sorted(keys, key=lambda k: k[0])

    def value(self, base, t):
        """WPF key-frame semantics: before the first key the base value runs into it (linear keys) or holds
        (discrete); between keys linear or hold; after the last key it holds."""
        ks = self.keys
        if not ks:
            return base
        if t < ks[0][0]:
            if ks[0][2] or base is None or ks[0][0] <= 0:
                return base
            return lerp(base, ks[0][1], t / ks[0][0])
        for a, b in zip(ks, ks[1:]):
            if a[0] <= t < b[0]:
                if b[2]:
                    return a[1]
                return lerp(a[1], b[1], (t - a[0]) / (b[0] - a[0]) if b[0] > a[0] else 1.0)
        return ks[-1][1]


def lerp(a, b, f):
    if isinstance(a, tuple):
        return tuple(x + (y - x) * f for x, y in zip(a, b))
    return a + (b - a) * f


PROPS = (("RotateTransform.Angle", "angle"), ("ScaleTransform.ScaleX", "sx"), ("ScaleTransform.ScaleY", "sy"),
         ("TranslateTransform.X", "tx"), ("TranslateTransform.Y", "ty"), ("SkewTransform.AngleX", "skx"),
         ("SkewTransform.AngleY", "sky"), ("(UIElement.Opacity)", "opacity"), ("(UIElement.Visibility)", "visible"),
         ("(Shape.Fill).(SolidColorBrush.Color)", "fill"), ("(FrameworkElement.Width)", "width"),
         ("(FrameworkElement.Height)", "height"), ("(Canvas.Left)", "left"), ("(Canvas.Top)", "top"))
SUPPORTED = {"angle", "sx", "sy", "tx", "ty", "opacity", "visible", "fill", "width", "height", "left", "top"}


PATH_BAND = 4.25             # canvas units: the height of one band of a polygon (Converter.path_bands)
ARC_STEP = 4.0               # degrees: one segment of an arc's ring (Converter.arc_segments)
REVEAL_SLICE = 16            # texture columns: one strip of a picture its canvas clips (Converter.reveal)
PATH_KEY = re.compile(r"\(PathFigure\.StartPoint\)|Segments\)\[(\d+)\]\.\(LineSegment\.Point\)")


def point(v):
    """(x, y) of a XAML point."""
    a = re.split(r"[,\s]+", (v or "").strip())
    return (fnum(a[0]), fnum(a[1]) if len(a) > 1 else 0.0)


CURVE_SCALE = 1              # texels per canvas unit of a drawn Path's picture (curve_picture)
CURVE_SUPERSAMPLE = 3        # sampled this many times finer each way, then reduced (smooth edges)


def path_data(d):
    """[[(x, y), ...] per figure] of a Path's Data (the geometry mini-language's M, L, C, Z as FM2023's pages use them;
    each cubic Bezier flattened into 12 lines), or None when it uses anything else."""
    toks = re.findall(r"[A-Za-z]|-?\d*\.?\d+(?:[eE][-+]?\d+)?", d or "")
    figs, cur, cmd, last, i = [], [], None, (0.0, 0.0), 0
    while i < len(toks):
        t = toks[i]
        if t.isalpha():
            if t not in "MLCZz":
                return None
            cmd, i = t, i + 1
            if t in "Zz":
                if cur:
                    figs.append(cur)
                cur = []
            continue
        if cmd == "M":
            if cur:
                figs.append(cur)
            last = (float(toks[i]), float(toks[i + 1]))
            cur, i, cmd = [last], i + 2, "L"
        elif cmd == "L":
            last = (float(toks[i]), float(toks[i + 1]))
            cur.append(last)
            i += 2
        elif cmd == "C":
            p = [float(x) for x in toks[i:i + 6]]
            if len(p) < 6:
                return None
            i += 6
            p0 = last
            for k in range(1, 13):
                u = k / 12.0
                a, b, c, e = (1 - u) ** 3, 3 * (1 - u) ** 2 * u, 3 * (1 - u) * u * u, u ** 3
                cur.append((a * p0[0] + b * p[0] + c * p[2] + e * p[4], a * p0[1] + b * p[1] + c * p[3] + e * p[5]))
            last = (p[4], p[5])
        else:
            return None
    if cur:
        figs.append(cur)
    return [f for f in figs if len(f) >= 2] or None


def curve_shape(e, ox=0.0, oy=0.0):
    """(figures in canvas units at offset ox, oy, fill RGBA or None, stroke RGBA or None, stroke width) of a Path element
    in its own Width x Height box (Stretch Fill maps the geometry's bounds onto the box less the stroke, as WPF does), or
    None when it cannot be drawn (no size, no paint, an unsupported command)."""
    figs = path_data(attr(e, "Data"))
    w, h = fnum(attr(e, "Width"), 0.0), fnum(attr(e, "Height"), 0.0)
    fill, stroke = colour(attr(e, "Fill")), colour(attr(e, "Stroke"))
    sw = fnum(attr(e, "StrokeThickness"), 0.0) if stroke else 0.0
    if not figs or w <= 0 or h <= 0 or not (fill or sw > 0):
        return None
    xs = [p[0] for f in figs for p in f]
    ys = [p[1] for f in figs for p in f]
    x0, y0 = min(xs), min(ys)
    if (attr(e, "Stretch") or "None") == "Fill":
        kx = (w - sw) / max(1e-6, max(xs) - x0)
        ky = (h - sw) / max(1e-6, max(ys) - y0)
        bx, by = sw / 2.0 - x0 * kx, sw / 2.0 - y0 * ky
    else:
        kx, ky, bx, by = 1.0, 1.0, 0.0, 0.0
    return ([[(ox + bx + p[0] * kx, oy + by + p[1] * ky) for p in f] for f in figs], fill, stroke, sw)


def curve_picture(shapes, w, h):
    """(tw, th, RGBA bytes) of shapes (curve_shape's, canvas units) drawn in order over a w x h canvas area, CURVE_SCALE
    texels a canvas unit, each sampled CURVE_SUPERSAMPLE times finer each way (smooth edges), its stroke over its fill."""
    tw, th = max(2, int(math.ceil(w * CURVE_SCALE))), max(2, int(math.ceil(h * CURVE_SCALE)))
    s = CURVE_SUPERSAMPLE
    k = CURVE_SCALE * s                                  # samples a canvas unit
    out = bytearray(tw * th * 4)
    for figs, fill, stroke, sw in shapes:
        polys = [[(p[0] * k, p[1] * k) for p in f] for f in figs]
        r = sw * k / 2.0
        xs = [p[0] for q in polys for p in q]
        ys = [p[1] for q in polys for p in q]
        # the shape's box in output texels (with its stroke), clipped to the picture
        X0, Y0 = max(0, int((min(xs) - r) // s) - 1), max(0, int((min(ys) - r) // s) - 1)
        X1, Y1 = min(tw, int((max(xs) + r) // s) + 2), min(th, int((max(ys) + r) // s) + 2)
        if X1 <= X0 or Y1 <= Y0:
            continue
        bw, bh = (X1 - X0) * s, (Y1 - Y0) * s
        loc = [[(p[0] - X0 * s, p[1] - Y0 * s) for p in q] for q in polys]
        fill_m = bytearray(bw * bh)
        if fill:
            _scan_fill(fill_m, bw, bh, [q for q in loc if len(q) >= 3], even_odd=True)
        stroke_m = bytearray(bw * bh) if sw > 0 else None
        if stroke_m is not None:
            for q in loc:
                for a, b in zip(q, q[1:] + q[:1]):
                    dx, dy = b[0] - a[0], b[1] - a[1]
                    ln = math.hypot(dx, dy)
                    if ln < 1e-9:
                        continue
                    nx, ny = -dy / ln * r, dx / ln * r
                    _scan_fill(stroke_m, bw, bh, [[(a[0] + nx, a[1] + ny), (b[0] + nx, b[1] + ny),
                                                   (b[0] - nx, b[1] - ny), (a[0] - nx, a[1] - ny)]])
                    # a round join at each corner
                    _scan_fill(stroke_m, bw, bh, [[(b[0] + r * math.cos(j * math.pi / 6),
                                                    b[1] + r * math.sin(j * math.pi / 6)) for j in range(12)]])
        cov_f = _reduce(fill_m, bw, bh, s) if fill else None
        cov_s = _reduce(stroke_m, bw, bh, s) if stroke_m is not None else None
        n = s * s
        cw = X1 - X0
        for ty in range(Y1 - Y0):
            for tx in range(cw):
                i = ty * cw + tx
                af = (fill[3] * cov_f[i] / n / 255.0) if cov_f else 0.0
                ast = (stroke[3] * cov_s[i] / n / 255.0) if cov_s else 0.0
                a = ast + af * (1.0 - ast)                   # the shape: its stroke over its fill
                if a <= 0.0:
                    continue
                col = [((stroke[c] * ast) if cov_s else 0.0) + ((fill[c] * af * (1.0 - ast)) if cov_f else 0.0)
                       for c in range(3)]
                o = ((Y0 + ty) * tw + X0 + tx) * 4
                da = out[o + 3] / 255.0                      # over what is already drawn
                ra = a + da * (1.0 - a)
                for c in range(3):
                    out[o + c] = min(255, round((col[c] + out[o + c] * da * (1.0 - a)) / ra))
                out[o + 3] = min(255, round(ra * 255))
    return tw, th, bytes(out)


def _reduce(mask, bw, bh, s):
    """[samples set per output texel] of a 0 / 1 mask reduced s x s."""
    cw = bw // s
    acc = [0] * (cw * (bh // s))
    for y in range(bh):
        row = mask[y * bw:(y + 1) * bw]
        if not any(row):
            continue
        base = (y // s) * cw
        for x in range(cw):
            v = sum(row[x * s:x * s + s])
            if v:
                acc[base + x] += v
    return acc


def _scan_fill(mask, w, h, polys, even_odd=False):
    """Set the mask's texels (1) inside the polygons, sampled at texel centres: even_odd the figures together by the
    even-odd rule (a Path's fill: holes stay open), else each polygon on its own (the stroke's quads and joins)."""
    groups = [polys] if even_odd else [[p] for p in polys]
    for grp in groups:
        edges = [(a, b) for p in grp for a, b in zip(p, p[1:] + p[:1]) if a[1] != b[1]]
        if not edges:
            continue
        y0 = max(0, int(math.floor(min(min(a[1], b[1]) for a, b in edges))))
        y1 = min(h - 1, int(math.ceil(max(max(a[1], b[1]) for a, b in edges))))
        for y in range(y0, y1 + 1):
            yc = y + 0.5
            xs = sorted(a[0] + (yc - a[1]) * (b[0] - a[0]) / (b[1] - a[1]) for a, b in edges
                        if (a[1] <= yc < b[1]) or (b[1] <= yc < a[1]))
            row = y * w
            for i in range(0, len(xs) - 1, 2):
                xa = max(0, int(math.ceil(xs[i] - 0.5)))
                xb = min(w - 1, int(math.floor(xs[i + 1] - 0.5)))
                if xb >= xa:
                    mask[row + xa:row + xb + 1] = b"\x01" * (xb - xa + 1)


class Page:
    def __init__(self, text, paths=False, arcs=False, curves=False):
        self.paths = paths           # read Path elements with an outline of straight lines (Converter.path_bands)
        self.arcs = arcs             # read ed:Arc elements and the Ellipses that mask them (Converter.arc_segments)
        # read every other drawable Path (its Data's lines and curves) as a picture of its own (curve_picture), an image
        # the storyboards can show and hide: a page drawn in curved shapes, its rev / fuel / boost bars rows of segments
        # switched on by Visibility keys (84 Paths, without this only its texts converted)
        self.curves = curves
        self.curve_textures = {}
        self.curve_nodes = []
        try:
            self.xml = ET.fromstring(text)
        except ET.ParseError as e:
            raise PageError(f"XAML does not parse: {e}")
        self.config, self.style, self.storyboards, self.controllers = {}, {}, OrderedDict(), []
        self.unsupported = Counter()
        self.clipping = set()        # names of canvases a storyboard sets to ClipToBounds
        for e in self.xml.iter():
            tag = local(e.tag)
            if tag == "DigitalGaugeConfig":
                self.config = {local(k): v for k, v in e.attrib.items()}
            elif tag == "Style" and "FastTextBlock" in (attr(e, "TargetType") or ""):
                for s in e:
                    if local(s.tag) == "Setter":
                        self.style[attr(s, "Property")] = attr(s, "Value")
            elif tag == "StoryboardController":
                m = re.search(r"\{Binding\s+(\w+)", attr(e, "SeekPct") or "")
                k = re.search(r"\{StaticResource\s+([^}]+)\}", attr(e, "Target") or "")
                if m and k:
                    self.controllers.append((m.group(1), k.group(1).strip()))
        for e in self.xml.iter():
            if local(e.tag) == "Storyboard" and attr(e, "Key"):
                self.storyboards[attr(e, "Key")] = self.read_storyboard(e)
        root = next((e for e in self.xml.iter() if local(e.tag) == "Canvas" and attr(e, "Name") == "LayoutRoot"),
                    None)
        if root is None:
            root = next((e for e in self.xml.iter() if local(e.tag) == "Canvas"), None)
        if root is None:
            raise PageError("no Canvas in the page")
        self.root = self.read_node(root, None)
        self.width = self.root.width or 1280.0
        self.height = self.root.height or 720.0
        self.by_name = {n.name: n for n in self.root.walk() if n.name}
        self.clipping |= {n.name for n in self.root.walk()
                          if n.kind == "canvas" and n.name and (attr(n.e, "ClipToBounds") or "").lower() == "true"}
        # storyboards -> bindings -> animated nodes
        self.bindings = OrderedDict()
        for binding, key in self.controllers:
            for an in self.storyboards.get(key, []):
                node = self.by_name.get(an.target)
                if node is None:
                    self.unsupported[f"animation of a missing element {an.target}"] += 1
                    continue
                if an.prop not in SUPPORTED and not (an.prop.startswith("pt") and node.kind == "path") and not (
                        an.prop == "endangle" and node.kind == "arc"):
                    self.unsupported[f"{an.prop} animation"] += 1
                    continue
                node.anims.append((binding, an))
                self.bindings.setdefault(binding, []).append(node)
        sought = {k for _, k in self.controllers}
        for key, anims in self.storyboards.items():
            if key not in sought and anims:
                self.unsupported[f"storyboard nobody seeks ({key})"] += 1
        if self.curve_nodes:
            self.curve_pictures()

    def curve_pictures(self):
        """The drawn Paths' pictures (curves): the ones no storyboard moves or shows (panels, scale marks, icons, a bar's
        empty segments) drawn in paint order into one picture of the page, which takes the first one's place in the tree;
        each animated one (a lit segment the tach / fuel / boost shows) a small picture of its own.  One picture for the
        fixed shapes keeps the scene to a few textures (a picture each made 83 of up to 1 MB)."""
        def offset(n):
            x = y = 0.0
            p = n
            while p is not None:
                if any(p.xf[k] != (1.0 if k in ("sx", "sy") else 0.0) for k in p.xf):
                    return None                       # a transformed shape or canvas: drawn on its own
                x, y = x + p.left, y + p.top
                p = p.parent
            return x, y
        static, first = [], None
        for n in list(self.root.walk()):           # a list: the fixed shapes leave the tree as they are drawn
            if n not in self.curve_nodes:
                continue
            o = offset(n)
            if not n.anims and n.visible and n.opacity > 0.0 and o is not None:
                static.append(curve_shape(n.e, o[0], o[1]))
                if first is None:
                    first = n
                else:
                    n.parent.children.remove(n)
            else:
                self.curve_textures[n.source] = curve_picture([curve_shape(n.e)], n.width or 1.0, n.height or 1.0)
        if first is not None:
            # the first fixed shape becomes the page-sized picture of them all (its parents' offsets taken back)
            o = offset(first.parent) if first.parent is not None else (0.0, 0.0)
            first.left, first.top = -o[0], -o[1]
            first.width, first.height = self.width, self.height
            first.name = first.name or "Curves"
            self.curve_textures[first.source] = curve_picture(static, self.width, self.height)
            self.curve_static = len(static)

    def read_storyboard(self, sb):
        out = []
        for a in sb:
            tag = local(a.tag)
            if not tag.endswith("UsingKeyFrames"):
                continue
            target, path = attr(a, "TargetName"), attr(a, "TargetProperty") or ""
            prop = next((p for s, p in PROPS if s in path), None)
            if prop is None and self.arcs and "Arc.EndAngle" in path:
                prop = "endangle"
            pm = PATH_KEY.search(path) if self.paths else None
            if pm:
                # a corner of a Path's outline: "pt0" the start, "pt<k+1>" the k-th line's end
                keys = [(keytime(attr(k, "KeyTime")), point(attr(k, "Value")), local(k.tag).startswith("Discrete"))
                        for k in a]
                out.append(Anim(target, f"pt{int(pm.group(1)) + 1 if pm.group(1) else 0}", keys))
                continue
            if prop is None and "ClipToBounds" in path:
                # a canvas set to clip its children (the 2023 Lotus Emira's TachGlow1 / TachGlow2, their width driven by
                # the tach): Converter.reveal
                if any((attr(k, "Value") or "").lower() == "true" for k in a):
                    self.clipping.add(target)
                continue
            if prop is None:
                self.unsupported[f"animation of {re.sub(r'\[\d\]', '', path)[:60]}"] += 1
                continue
            keys = []
            for k in a:
                kt = local(k.tag)
                t = keytime(attr(k, "KeyTime"))
                v = attr(k, "Value")
                if v is None:
                    vv = [c for c in k if local(c.tag).endswith(".Value")]
                    v = "".join(vv[0].itertext()).strip() if vv else None
                discrete = kt.startswith("Discrete")
                if prop == "visible":
                    val = 1.0 if v and "Visible" in v else 0.0
                    discrete = True
                elif prop == "fill":
                    val = colour(v)
                    if val is None:
                        continue
                else:
                    val = fnum(v)
                keys.append((t, val, discrete))
            out.append(Anim(target, prop, keys))
        return out

    def read_node(self, e, parent):
        tag = local(e.tag)
        kind = {"Canvas": "canvas", "Rectangle": "rect", "Image": "image", "FastTextBlock": "text"}.get(tag)
        if tag == "Path" and self.paths:
            fig = next((c for c in e.iter() if local(c.tag) == "PathFigure"), None)
            lines = [c for c in fig if local(c.tag) == "LineSegment"] if fig is not None else []
            fill = colour(attr(e, "Fill"))
            if fig is not None and lines and fill and len(lines) == sum(1 for c in fig.iter()) - 1 - sum(
                    1 for c in fig.iter() if local(c.tag) == "PathFigure.Segments" or local(c.tag) == "PathSegmentCollection"):
                n = XNode("path", e, parent)
                n.fill = fill
                n.points = [point(attr(fig, "StartPoint"))] + [point(attr(c, "Point")) for c in lines]
                return n
        if tag == "Path" and self.curves and attr(e, "Data") and curve_shape(e) is not None:
            n = XNode("image", e, parent)
            n.source = f"__curve{len(self.curve_nodes):03d}"
            self.curve_nodes.append(n)
            return n
        if tag in ("Arc", "Ellipse") and self.arcs and colour(attr(e, "Fill")):
            n = XNode(tag.lower(), e, parent)
            n.fill = colour(attr(e, "Fill"))
            n.arc = {"start": fnum(attr(e, "StartAngle")), "end": fnum(attr(e, "EndAngle")),
                     "thickness": fnum(attr(e, "ArcThickness")), "percent": (attr(e, "ArcThicknessUnit") or "") == "Percent"}
            n.mask_r, n.masks = None, None
            if tag == "Ellipse" and parent is not None:
                # an Ellipse right after an Arc, opaque, round, concentric and inside it: the Arc's mask (a power and a
                # torque ring drawn as red pies under black discs)
                prev = parent.children[-1] if parent.children else None
                if (prev is not None and prev.kind == "arc" and n.fill[3] == 255 and n.width and n.height
                        and abs(n.width - n.height) < 0.5 and prev.width and prev.height
                        and abs((n.left + n.width / 2) - (prev.left + prev.width / 2)) < 1.0
                        and abs((n.top + n.height / 2) - (prev.top + prev.height / 2)) < 1.0
                        and n.width < min(prev.width, prev.height) and not any(n.xf[k] for k in ("angle", "tx", "ty"))):
                    prev.mask_r, n.masks = n.width / 2.0, prev
            return n
        if kind is None:
            if tag in ("Path", "Ellipse", "Arc", "Line", "Polygon", "Border", "Grid", "TextBlock"):
                self.unsupported[f"{tag} element"] += 1
            return None
        n = XNode(kind, e, parent)
        if kind == "rect":
            n.fill = colour(attr(e, "Fill"))
            if n.fill is None and any(local(c.tag) == "Rectangle.Fill" for c in e):
                self.unsupported["gradient / image fill"] += 1
            if any(local(c.tag) == "Rectangle.OpacityMask" for c in e):
                self.unsupported["opacity mask"] += 1
        elif kind == "image":
            src = attr(e, "Source") or ""
            n.source = src.replace("\\", "/").rsplit("/", 1)[-1].rsplit(".", 1)[0].lower()
        elif kind == "canvas":
            n.fill = colour(attr(e, "Background"))
        elif kind == "text":
            m = re.search(r"\{Binding\s+(\w+)", attr(e, "Text") or "")
            n.text = {"binding": m.group(1) if m else None, "literal": None if m else (attr(e, "Text") or ""),
                      "font": attr(e, "FontFamily") or self.style.get("FontFamily") or "DG1_Arial",
                      "size": fnum(attr(e, "FontSize") or self.style.get("FontSize"), 12.0),
                      "colour": colour(attr(e, "Foreground") or self.style.get("Foreground")) or (255, 255, 255, 255),
                      "align": attr(e, "TextAlignment") or self.style.get("TextAlignment") or "Left"}
            if n.xf["skx"] or n.xf["sky"]:
                self.unsupported["skewed text (drawn upright)"] += 1
        for c in e:
            cn = self.read_node(c, n)
            if cn is not None:
                n.children.append(cn)
        return n


# ----------------------------------------------------------------------------------------------
# Transforms.  Affine m = (a, b, c, d, e, f): x' = a x + c y + e, y' = b x + d y + f.

def mul(m, n):
    a, b, c, d, e, f = m
    a2, b2, c2, d2, e2, f2 = n
    return (a * a2 + c * b2, b * a2 + d * b2, a * c2 + c * d2, b * c2 + d * d2, a * e2 + c * f2 + e,
            b * e2 + d * f2 + f)


def apply(m, x, y):
    return (m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5])


IDENT = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)


def wpf_local(n, v):
    """The node's matrix (its own pixels -> its parent canvas, y down) for property values v (dict)."""
    w, h = v["width"] or 0.0, v["height"] or 0.0
    ox, oy = n.origin[0] * w, n.origin[1] * h
    a = math.radians(v["angle"])
    ca, sa = math.cos(a), math.sin(a)
    m = (1.0, 0.0, 0.0, 1.0, v["left"] + ox + v["tx"], v["top"] + oy + v["ty"])
    m = mul(m, (ca, sa, -sa, ca, 0.0, 0.0))
    m = mul(m, (1.0, math.tan(math.radians(v["sky"])), math.tan(math.radians(v["skx"])), 1.0, 0.0, 0.0))
    m = mul(m, (v["sx"], 0.0, 0.0, v["sy"], 0.0, 0.0))
    return mul(m, (1.0, 0.0, 0.0, 1.0, -ox, -oy))


def values(n, seek):
    """A node's property values with the page's bindings at `seek` ({binding: 0..1})."""
    v = {p: n.base(p) for p in ("sx", "sy", "skx", "sky", "angle", "tx", "ty", "opacity", "visible", "width",
                                "height", "left", "top", "fill")}
    for binding, an in n.anims:
        v[an.prop] = an.value(v[an.prop] if an.prop in v else n.base(an.prop), seek.get(binding, 0.0))
    return v


def evaluate(page, seek, texts=None):
    """The page drawn at `seek`: [(kind, node, matrix to page pixels, values, opacity)] in paint order (WPF)."""
    out = []

    def rec(n, parent_m, parent_op):
        v = values(n, seek)
        if v["visible"] < 0.5:
            return
        m = mul(parent_m, wpf_local(n, v))
        op = parent_op * v["opacity"]
        if n.kind == "canvas":
            if n.fill and n.width and n.height:
                out.append(("rect", n, m, dict(v, fill=n.fill), op))
            for c in n.children:
                rec(c, m, op)
        else:
            out.append((n.kind, n, m, v, op))
    rec(page.root, IDENT, 1.0)
    return out


# ----------------------------------------------------------------------------------------------
# Conversion

def scene_trs(n, v, leaf):
    """(position (x, y), rotation (radians, ccw), scale (x, y), pivot (x, y)) of a node in its parent group's frame
    (origin at the parent canvas's top-left, y up).  A leaf is FM4's 100 x 100 rectangle scaled to its size; a group's
    own frame is its canvas's top-left.  No skew."""
    w, h = v["width"] or 0.0, v["height"] or 0.0
    ox, oy = n.origin[0] * w, n.origin[1] * h
    rot = -math.radians(v["angle"])
    if leaf:
        k = (w / 100.0, h / 100.0)
        c = (v["left"] + w / 2.0, -(v["top"] + h / 2.0))
        o = (ox - w / 2.0, -(oy - h / 2.0))
        pos = (c[0] + o[0] + v["tx"], c[1] + o[1] - v["ty"])
        scale = (v["sx"] * k[0], v["sy"] * k[1])
        pivot = (o[0] / k[0] if k[0] else 0.0, o[1] / k[1] if k[1] else 0.0)
    else:
        pos = (v["left"] + ox + v["tx"], -(v["top"] + oy + v["ty"]))
        scale = (v["sx"], v["sy"])
        pivot = (ox, -oy)
    return pos, rot, scale, pivot


def key_times(n, binding):
    ts = {0.0}
    for b, an in n.anims:
        if b == binding:
            for t, _, discrete in an.keys:
                ts.add(min(1.0, max(0.0, t)))
                if discrete and t > 0:
                    ts.add(max(0.0, t - 0.001))
    return sorted(ts)


class Converter:
    def __init__(self, page, media, textures, report, static_defaults=False):
        self.page, self.media, self.textures, self.report = page, media, textures, report
        self.static_defaults = static_defaults
        self.b = anark.DashBuilder(media, int(page.width), int(page.height))
        self.paint = 0
        self.groups = {}             # (id(dest), id(canvas)) -> Node
        self.components = OrderedDict()   # binding -> Node
        self.converted = Counter()

    def binding_of(self, n):
        """The binding whose storyboards animate this node or its nearest animated ancestor canvas."""
        while n is not None:
            bs = {b for b, _ in n.anims}
            if bs:
                if len(bs) > 1:
                    self.report.setdefault("notes", []).append(f"{n.name}: animated by {sorted(bs)}; uses the first")
                return sorted(bs)[0], n
            n = n.parent
        return None, None

    def open_component(self, binding, parent):
        var = SEEK_BINDINGS.get(binding.lower())
        comp = self.b.component(parent, "Gauge_" + binding, progress_end=PROGRESS_END)
        self.components[binding] = comp
        if var:
            self.b.bind(var, comp)
        else:
            self.report.setdefault("notes", []).append(f"no FM4 contract variable for {{Binding {binding}}}: "
                                                       f"its component stays at its start")
        return comp

    def group_for(self, canvas, dest, binding):
        """The scene group standing for `canvas` under `dest` (made on first use, with its ancestors)."""
        if canvas is None:
            return dest
        key = (id(dest), id(canvas))
        parent = self.group_for(canvas.parent, dest, binding)
        g = self.groups.get(key)
        # reused only while it is still the last thing in its parent: anything added after it is drawn later, so
        # a later element of this canvas gets a new copy of the group (the tree order stays the paint order)
        if g is not None and parent.children and parent.children[-1] is g:
            return g
        v = values(canvas, {})
        if canvas.parent is None:
            pos, rot, scale, pivot = (-self.page.width / 2.0, self.page.height / 2.0), 0.0, (1.0, 1.0), (0.0, 0.0)
        else:
            pos, rot, scale, pivot = scene_trs(canvas, v, False)
        g = self.b.group(parent, canvas.name or "Canvas", (pos[0], pos[1], 0.0))
        g.bsg.rot = (-0.0, -0.0, rot)
        g.bsg.scale = (scale[0], scale[1], 1.0)
        g.bsg.pivot = (pivot[0], pivot[1], 0.0)
        self.groups[key] = g
        if binding and any(b == binding for b, _ in canvas.anims):
            self.animate(canvas, g, binding, False)
        return g

    def animate(self, n, node, binding, leaf):
        comp = self.components[binding]
        props = {an.prop for b, an in n.anims if b == binding}
        ts = key_times(n, binding)
        samples = [(t, values(n, {binding: t})) for t in ts]
        ms = [int(round(t * PROGRESS_END)) for t, _ in samples]
        # keep times strictly rising (two keys on one ms after rounding)
        keep = [i for i in range(len(ms)) if i == 0 or ms[i] > ms[i - 1]]
        samples = [samples[i] for i in keep]
        ms = [ms[i] for i in keep]
        trs = [scene_trs(n, v, leaf) for _, v in samples]
        if props & {"angle"}:
            self.b.animate(comp, node, "rotation", [(t, r[1]) for t, r in zip(ms, trs)])
        if props & {"tx", "ty", "left", "top", "angle", "width", "height", "sx", "sy"}:
            if len({r[0] for r in trs}) > 1:
                self.b.animate(comp, node, "position", [(t, r[0]) for t, r in zip(ms, trs)])
        if props & {"sx", "sy", "width", "height"}:
            self.b.animate(comp, node, "scale", [(t, r[2]) for t, r in zip(ms, trs)])
            if len({r[3] for r in trs}) > 1:
                self.b.animate(comp, node, "pivot", [(t, r[3]) for t, r in zip(ms, trs)])
        if props & {"opacity", "visible"}:
            alpha = (n.fill[3] / 255.0) if (n.kind == "rect" and n.fill) else 1.0
            self.b.animate(comp, node, "opacity",
                           [(t, 100.0 * alpha * v["opacity"] * (1.0 if v["visible"] >= 0.5 else 0.0))
                            for t, (_, v) in zip(ms, samples)])
        if "fill" in props and node.kind == "model" and not node.children[0].children:
            self.b.animate(comp, node, "diffuse", [(t, tuple(float(c) for c in v["fill"][:3])) for t, (_, v) in
                                                   zip(ms, samples)])
        elif "fill" in props:
            self.report.setdefault("notes", []).append(f"{n.name}: colour animation on a non-rectangle left out")
        self.converted["animated elements"] += 1

    def run(self):
        """Every drawn element in paint order, reordered so that each binding's elements are one run (nested or
        apart) without changing the order of any two that overlap on screen, then emitted: a binding's component
        holds its run (static elements inside the run too), so the tree order is the paint order as well as z."""
        recs = []
        self.walk(self.page.root, recs)
        order = self.order(recs)
        span = {}
        for pos, i in enumerate(order):
            b = recs[i][2]
            if b is not None:
                s, e = span.get(b, (pos, pos))
                span[b] = (min(s, pos), max(e, pos))
        stack = []                        # open (binding, component), outermost first
        for pos, i in enumerate(order):
            while stack and span[stack[-1][0]][1] < pos:
                stack.pop()
            n, background, binding, anim_root = recs[i]
            if binding is not None and binding not in [b for b, _ in stack]:
                parent = stack[-1][1] if stack else self.b.layer
                stack.append((binding, self.open_component(binding, parent)))
            dest = self.components[binding] if binding is not None else (stack[-1][1] if stack else self.b.layer)
            self.leaf(n, background, binding, anim_root, dest, pos + 1)
        return self.b

    def walk(self, n, recs):
        if n.kind == "canvas":
            if not self.shown(n):
                return
            if n.fill and n.fill[3] and n.width and n.height:
                recs.append((n, True) + self.binding_of(n))
            for c in n.children:
                self.walk(c, recs)
        elif self.shown(n):
            recs.append((n, False) + self.binding_of(n))

    def box(self, n, background, seeks):
        """Page-pixel bounding box of an element over a few binding states."""
        xs, ys = [], []
        for seek in seeks:
            m = IDENT
            chain = []
            p = n
            while p is not None:
                chain.append(p)
                p = p.parent
            for q in reversed(chain):
                m = mul(m, wpf_local(q, values(q, seek)))
            v = values(n, seek)
            w, h = v["width"] or 0.0, v["height"] or 0.0
            if n.kind == "text":
                w = w or n.text["size"] * 4
                h = n.text["size"] * 1.2
            elif n.kind == "image" and (not w or not h) and n.source in self.textures:
                w, h = self.textures[n.source][:2]
            for x, y in ((0, 0), (w, 0), (w, h), (0, h)):
                X, Y = apply(m, x, y)
                xs.append(X)
                ys.append(Y)
        return (min(xs), min(ys), max(xs), max(ys))

    def order(self, recs):
        bindings = sorted({r[2] for r in recs if r[2]})
        seeks = [{b: t for b in bindings} for t in (0.0, 0.25, 0.5, 0.75, 1.0)]
        boxes = [self.box(r[0], r[1], seeks) for r in recs]

        def overlap(i, j):
            a, b = boxes[i], boxes[j]
            return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]

        order = list(range(len(recs)))

        def move(seq, frm, to):
            """seq with the item at frm moved to index `to` (of the result), or None if it would pass an item it
            overlaps."""
            item = seq[frm]
            lo, hi = (to, frm) if to < frm else (frm + 1, to + 1)
            if any(overlap(item, seq[k]) for k in range(lo, hi)):
                return None
            out = seq[:frm] + seq[frm + 1:]
            out.insert(to, item)
            return out

        for _ in range(4 * len(recs) + 10):
            pos = {i: k for k, i in enumerate(order)}
            span = {}
            for b in bindings:
                ks = [pos[i] for i, r in enumerate(recs) if r[2] == b]
                span[b] = (min(ks), max(ks))
            bad = None
            for b in bindings:
                for c in bindings:
                    if b == c:
                        continue
                    sb, eb = span[b]
                    sc, ec = span[c]
                    if sb < sc <= eb and (ec > eb or any(recs[order[k]][2] == b for k in range(sc, ec + 1))):
                        bad = (b, c)
                        break
                if bad:
                    break
            if bad is None:
                return order
            b, c = bad
            sb, eb = span[b]
            sc, ec = span[c]
            new = None
            if ec > eb:
                # c's items after b's end, moved in front of b's last item: c nests in b
                k = max(k for k in range(sc, ec + 1) if recs[order[k]][2] == c)
                new = move(order, k, eb)
            if new is None:
                # a b item inside c's run, moved before c starts or after c ends
                ks = [k for k in range(sc, min(ec, eb) + 1) if recs[order[k]][2] == b]
                if ks:
                    new = move(order, ks[0], sc) or move(order, ks[-1], ec)
            if new is None:
                # c's first item moved after b's end: apart
                new = move(order, sc, eb)
            if new is None:
                break
            order = new
        self.report.setdefault("notes", []).append(
            "draw order: the bindings' elements could not be put into separate runs; the tree order differs from "
            "the paint order (z still follows it)")
        return order

    def shown(self, n):
        """False for an element that never shows: hidden or transparent and not made visible by a binding."""
        v = values(n, {})
        animated = any(an.prop in ("visible", "opacity") for _, an in n.anims)
        if animated:
            return True
        if v["visible"] < 0.5 or v["opacity"] <= 0.0:
            self.converted["hidden elements left out"] += 1
            return False
        return True

    def leaf(self, n, background, binding, anim_root, dest, paint):
        # a canvas's background lies in the canvas's own group, at its top-left
        parent = self.group_for(n if background else n.parent, dest, binding)
        z = -float(paint)
        v = values(n, {})
        name = (n.name or n.kind) + ("_Background" if background else "")
        if n.kind == "path":
            self.path_bands(n, parent, binding, z)
            return
        if n.kind == "arc":
            self.arc_segments(n, parent, binding, z)
            return
        if n.kind == "ellipse":
            if n.masks is not None:
                self.converted["arc masks (the arcs' inner edges)"] += 1
            else:
                self.page.unsupported["Ellipse element"] += 1
            return
        if n.kind == "text":
            # FM4's UIContract binds a TEXT_* variable to one element's path: a second text bound to the same value
            # would take it and leave the first showing its placeholder (the 2015 Cayman GTS's page has the clock
            # twice, Text_Clock_2 at the top and Text_Clock in the info panel), so the first one keeps it and later
            # ones are left out
            var = TEXT_BINDINGS.get((n.text["binding"] or "").lower())
            bound = self.__dict__.setdefault("_text_vars", set())
            if var in bound:
                self.converted[f"texts left out (a second {var})"] += 1
                return
            if var:
                bound.add(var)
            node = self.text(n, parent, v, z)
        else:
            if background:
                v = dict(v, sx=1.0, sy=1.0, angle=0.0, tx=0.0, ty=0.0, left=0.0, top=0.0, opacity=1.0)
            w, h = v["width"], v["height"]
            tex = None
            if n.kind == "image" and not background and self.reveal(n, parent, binding, z, v):
                return
            if n.kind == "image":
                tex = self.texture(n)
                if tex is None:
                    return
                if not w or not h:
                    tw, th = self.textures[n.source][:2]
                    w, h = w or tw, h or th
                    v = dict(v, width=w, height=h)
            if not w or not h:
                self.converted["elements without a size left out"] += 1
                return
            pos, rot, scale, pivot = scene_trs(n, v, True)
            col = (n.fill or (255, 255, 255, 255)) if n.kind != "image" else (255, 255, 255, 255)
            opacity = 100.0 * v["opacity"] * (col[3] / 255.0)
            node = self.b.rect(parent, name, (0.0, 0.0), (100.0, 100.0), z=z, colour=col[:3], opacity=opacity,
                               texture=tex)
            b = node.bsg
            b.pos, b.rot = (pos[0], pos[1], z), (-0.0, -0.0, rot)
            b.scale, b.pivot = (scale[0], scale[1], 1.0), (pivot[0], pivot[1], 0.0)
            self.converted["textured rectangles" if tex else "rectangles"] += 1
        if binding is not None and anim_root is n and not background:
            self.animate(n, node, binding, n.kind != "text")

    def reveal(self, n, parent, binding, z, v):
        """An Image in a canvas that clips it (Page.clipping) and whose width the binding drives, as vertical strips of
        REVEAL_SLICE texture columns, each its own crop, shown once the clip's edge
        passes its middle: FM4's scenes do not clip, and drawn whole the picture
        never swept. The 2023 Lotus Emira's tach line (TachGlow1: a white line
        revealed 8 -> 710 of 900 up to 7,000 rpm; TachGlow2 its red end, 660 -> 842,
        up to 9,000). True when done; False leaves the image to the usual path."""
        canvas = n.parent
        if (canvas is None or canvas.name not in self.page.clipping or binding is None
                or not any(b == binding and an.prop == "width" for b, an in canvas.anims)
                or n.anims or v["angle"] or v["sx"] != 1.0 or v["sy"] != 1.0 or v["tx"] or v["ty"]
                or n.source not in self.textures):
            return False
        tw, th, rgba = self.textures[n.source][:3]
        w, h = v["width"] or float(tw), v["height"] or float(th)
        steps = [i / float(PROGRESS_END) for i in range(PROGRESS_END + 1)]
        edges = [values(canvas, {binding: t})["width"] or 0.0 for t in steps]
        comp = self.components[binding]
        made = 0
        for c0 in range(0, tw, REVEAL_SLICE):
            c1 = min(tw, c0 + REVEAL_SLICE)
            a, b = v["left"] + c0 * w / tw, v["left"] + c1 * w / tw     # canvas units
            mid = (a + b) / 2.0
            if a < 0.0 or mid > max(edges):
                continue                                   # never inside the clip
            crop = b"".join(bytes(rgba[(y * tw + c0) * 4:(y * tw + c1) * 4]) for y in range(th))
            if not any(crop[3::4]):
                continue                                   # a clear strip
            name = f"{n.source.upper()}_R{c0 // REVEAL_SLICE}"
            if name.lower() not in self.b.textures:
                self.b.add_texture(name, c1 - c0, th, crop)
            pos, rot, scale, pivot = scene_trs(n, dict(v, left=a, width=b - a, height=h), True)
            node = self.b.rect(parent, f"{n.name or 'Image'}_R{c0 // REVEAL_SLICE}", (0.0, 0.0), (100.0, 100.0), z=z,
                               opacity=100.0 * v["opacity"], texture=name)
            node.bsg.pos, node.bsg.rot = (pos[0], pos[1], z), (-0.0, -0.0, rot)
            node.bsg.scale, node.bsg.pivot = (scale[0], scale[1], 1.0), (pivot[0], pivot[1], 0.0)
            at = next(i for i, e in enumerate(edges) if e >= mid)
            if at > 0:
                full = 100.0 * v["opacity"]
                keys = [(0, 0.0), (at - 1, 0.0), (at, full), (PROGRESS_END, full)]
                keys = [k for i, k in enumerate(keys) if i == 0 or k[0] > keys[i - 1][0]]
                self.b.animate(comp, node, "opacity", keys)
            made += 1
        self.converted["clipped pictures as strips"] += 1
        self.converted["picture strips"] += made
        return True

    def path_bands(self, n, parent, binding, z):
        """A Path of straight lines as a stack of thin rectangles, PATH_BAND high: FM4's scenes draw only rectangles, and a
        rectangle's width can be driven.  Each band runs across the outline at its height for the corners at each
        seek, so a corner moving with the tach sweeps the shape (the 2021 AMG ONE's rev sweep, four translucent
        polygons).  A band of no width is a rectangle scaled to 0."""
        corners = [p for p in {an.prop for b, an in n.anims if b == binding}]
        v0 = values(n, {})
        if v0["angle"] or v0["sx"] != 1.0 or v0["sy"] != 1.0 or v0["skx"] or v0["sky"]:
            self.report.setdefault("notes", []).append(f"{n.name}: a transformed Path left out")
            return
        times = sorted({0.0, 1.0} | {min(1.0, max(0.0, t)) for b, an in n.anims if b == binding
                                     for t, _, _ in an.keys}) if binding else [0.0]
        times = sorted(set(times) | {(a + b) / 2 for a, b in zip(times, times[1:]) if b - a > 0.01})
        outlines = []
        for t in times:
            vt = values(n, {binding: t} if binding else {})
            outlines.append([vt.get(f"pt{k}", n.points[k]) for k in range(len(n.points))])
        ys = [p[1] for o in outlines for p in o]
        y0, y1 = min(ys), max(ys)
        count = max(1, int(math.ceil((y1 - y0) / PATH_BAND)))
        band = (y1 - y0) / count
        col = n.fill
        opacity = 100.0 * v0["opacity"] * (col[3] / 255.0)
        ox, oy = v0["left"] + v0["tx"], v0["top"] + v0["ty"]

        def across(outline, y):
            """(x0, x1) of the outline at height y, or None."""
            xs = []
            for a, b in zip(outline, outline[1:] + outline[:1]):
                if (a[1] <= y < b[1]) or (b[1] <= y < a[1]):
                    xs.append(a[0] + (y - a[1]) / (b[1] - a[1]) * (b[0] - a[0]))
            return (min(xs), max(xs)) if len(xs) >= 2 else None
        ms = [int(round(t * PROGRESS_END)) for t in times]
        keep = [i for i in range(len(ms)) if i == 0 or ms[i] > ms[i - 1]]
        made = 0
        for j in range(count):
            y = y0 + (j + 0.5) * band
            spans = [across(outlines[i], y) for i in keep]
            first = next((s for s in spans if s), None)
            if first is None:
                continue
            # the empty parts of the sweep sit, of no width, at the band's first edge
            # (a sliver under a canvas unit wide too: the outlines' corners do not quite meet at seek 0)
            rects = [s if s and s[1] - s[0] >= 1.0 else ((s or first)[0], (s or first)[0]) for s in spans]
            trs = [((ox + (a + b) / 2.0, -(oy + y)), (max(0.0, (b - a)) / 100.0, band / 100.0)) for a, b in rects]
            node = self.b.rect(parent, f"{n.name or 'path'}_band{j}", (0.0, 0.0), (100.0, 100.0), z=z, colour=col[:3],
                               opacity=opacity, texture=None)
            node.bsg.pos, node.bsg.rot = (trs[0][0][0], trs[0][0][1], z), (-0.0, -0.0, 0.0)
            node.bsg.scale, node.bsg.pivot = (trs[0][1][0], trs[0][1][1], 1.0), (0.0, 0.0, 0.0)
            if binding is not None and len({r for r in rects}) > 1:
                comp = self.components[binding]
                t_ms = [ms[i] for i in keep]
                self.b.animate(comp, node, "position", [(t, r[0]) for t, r in zip(t_ms, trs)])
                self.b.animate(comp, node, "scale", [(t, r[1]) for t, r in zip(t_ms, trs)])
            made += 1
        self.converted["polygons as bands"] += 1
        self.converted["polygon bands"] += made

    def arc_segments(self, n, parent, binding, z):
        """An ed:Arc as a ring of rectangles, ARC_STEP degrees each, from its inner edge (its thickness, or the Ellipse
        that masks it) to its rim, each shown while the arc covers its middle: FM4's scenes draw only rectangles, and an
        EndAngle the binding drives sweeps the ring.  Angles from 12 o'clock, clockwise, as the Arc's own, turned by its
        RotateTransform."""
        v0 = values(n, {})
        w, h = v0["width"] or 0.0, v0["height"] or 0.0
        if v0["sx"] != 1.0 or v0["sy"] != 1.0 or v0["skx"] or v0["sky"] or not w or abs(w - h) > 0.5:
            self.report.setdefault("notes", []).append(f"{n.name}: a scaled, skewed or oval Arc left out")
            return
        rim = w / 2.0
        a = n.arc
        inner = rim * (1.0 - a["thickness"]) if a["percent"] else rim - a["thickness"]
        inner = max(0.0, inner, n.mask_r or 0.0)
        if inner >= rim:
            return
        cx, cy = apply(wpf_local(n, v0), w / 2.0, h / 2.0)
        sought = binding is not None and any(b == binding and an.prop == "endangle" for b, an in n.anims)
        steps = [i / float(PROGRESS_END) for i in range(PROGRESS_END + 1)] if sought else [0.0]
        ends = [values(n, {binding: t} if sought else {}).get("endangle", a["end"]) for t in steps]
        lo, hi = min([a["start"]] + ends), max([a["start"]] + ends)
        if hi - lo <= 0.0:
            return
        count = max(1, int(math.ceil((hi - lo) / ARC_STEP)))
        step = (hi - lo) / count
        # each a little wider than its share of the rim, so no seam shows between them
        chord = 2.0 * rim * math.sin(math.radians(step) / 2.0) + 0.75
        col = n.fill
        full = 100.0 * v0["opacity"] * (col[3] / 255.0)
        comp = self.components.get(binding) if sought else None
        made = 0
        for k in range(count):
            mid = lo + (k + 0.5) * step
            on = [min(a["start"], e) <= mid <= max(a["start"], e) for e in ends]
            if not any(on):
                continue
            ang = math.radians(mid + v0["angle"])
            r = (inner + rim) / 2.0
            x, y = cx + r * math.sin(ang), cy - r * math.cos(ang)
            node = self.b.rect(parent, f"{n.name or 'arc'}_seg{k}", (0.0, 0.0), (100.0, 100.0), z=z, colour=col[:3],
                               opacity=full, texture=None)
            node.bsg.pos, node.bsg.rot = (x, -y, z), (-0.0, -0.0, -ang)
            node.bsg.scale, node.bsg.pivot = (chord / 100.0, (rim - inner) / 100.0, 1.0), (0.0, 0.0, 0.0)
            if comp is not None and not all(on):
                keys, prev = [], None
                for ms, o in enumerate(on):
                    val = full if o else 0.0
                    if val != prev:
                        if prev is not None and ms - 1 > keys[-1][0]:
                            keys.append((ms - 1, prev))
                        keys.append((ms, val))
                        prev = val
                if keys[-1][0] < PROGRESS_END:
                    keys.append((PROGRESS_END, prev))
                self.b.animate(comp, node, "opacity", keys)
            made += 1
        self.converted["arcs as rings"] += 1
        self.converted["arc segments"] += made

    def texture(self, n):
        if n.source not in self.textures:
            self.report.setdefault("notes", []).append(f"{n.name}: no texture {n.source} in the car")
            return None
        w, h, rgba = self.textures[n.source]
        name = n.source.upper()
        if name.lower() not in self.b.textures:
            self.b.add_texture(name, w, h, rgba)
        return name

    def text(self, n, parent, v, z):
        t = n.text
        size = t["size"]
        w = v["width"] or 0.0
        align = t["align"].lower()
        halign = {"left": 0, "center": 1, "right": 2}.get(align, 0)
        font = FONTS.get(t["font"].strip().lower(), "dg1")
        # the same em in FM4 (its sizes are whole points), and the anchor placed so that FM4's baseline
        # (anark.text_baseline) lands on FM2023's, at the aligned edge, through the text's own scale / rotation
        # about its origin (a text block's height is its line); skew is dropped
        fm4_size = max(1, int(round(size * TEXT_POINTS)))
        line, base = text_line(font, size)
        box = dict(v, width=w, height=v["height"] or line, skx=0.0, sky=0.0)
        x, y = apply(wpf_local(n, box), {0: 0.0, 1: w / 2.0, 2: w}[halign],
                     base - anark.text_baseline(font, fm4_size))
        # a static text's words go in the .fbf default too when the car asks (static_defaults): FM4 draws an unbound
        # text blank with only the .bgf string, and draws it with the default (the 2021 AMG ONE's "0.0" delta: F10
        # frame-9762 showed it missing, the player saw it in game with the default)
        static = t["literal"] if self.static_defaults and not t["binding"] and t["literal"] else ""
        node = self.b.text(parent, n.name or "Text", (x, -y), fm4_size, font=font, halign=halign, colour=t["colour"][:3],
                           z=z, scale=(v["sx"], v["sy"]), opacity=100.0 * v["opacity"], sample=t["literal"] or "0",
                           default=static)
        if v["angle"]:
            node.bsg.rot = (-0.0, -0.0, -math.radians(v["angle"]))
            node.props = [(k, anark.f2u(-math.radians(v["angle"])) if k == anark.prop_key("rotation.z", anark.T_FLOAT)
                           else val) for k, val in node.props]
        var = TEXT_BINDINGS.get((t["binding"] or "").lower())
        if var:
            self.b.bind(var, node)
            self.converted[f"texts bound ({var})"] += 1
        elif t["binding"]:
            self.report.setdefault("notes", []).append(f"text {n.name}: no FM4 value for {{Binding {t['binding']}}}")
        else:
            self.converted["static texts"] += 1
        return node


MS_TO_KMH, MS_TO_MPH = 3.6, 3600 / 1609.344


def apply_config(b, page, bindings):
    c = page.config

    def flag(k):
        return (c.get(k) or "").lower() == "true"
    b.set("LIST_SPEED_UNIT", 0 if flag("UseMPH") else 1)                 # 0 mph, 1 km/h [I: FM4's textures]
    b.set("LIST_EXTERNAL_TEMP_UNITS", 0 if flag("UseDegreesF") else 1)
    if "Tach" in bindings or "TachMem" in bindings:
        b.set("LONG_MAX_TACH", int(round(fnum(c.get("MaxRpm")))))
    if "AnalogSpeed" in bindings:
        # FM2023's MaxSpeed is metres per second, FM4's LONG_MAX_SPEED the dash's own unit: the 458 (both games)
        # 103 m/s -> FM4's 370 km/h, the LFA 90.82 m/s -> FM4's 203 mph.  Copied as it was, the 2017 Alpine A110's
        # needle ran to its end at 75 km/h
        mph = str(c.get("UseMPH", "")).lower() == "true"
        b.set("LONG_MAX_SPEED", int(round(fnum(c.get("MaxSpeed")) * (MS_TO_MPH if mph else MS_TO_KMH))))
    if "AnalogGear" in bindings:
        b.set("LONG_MIN_GEAR", int(round(fnum(c.get("MinGear")))))
        b.set("LONG_MAX_GEAR", int(round(fnum(c.get("MaxGear")))))
    if "BoostAnim" in bindings:
        b.set("FLOAT_MIN_BOOST", anark.f2u(fnum(c.get("MinBoost"))))
        b.set("FLOAT_MAX_BOOST", anark.f2u(fnum(c.get("MaxBoost"))))


def convert(page_text, media, textures, paths=False, arcs=False, static_defaults=False, curves=False):
    """(DashBuilder, report): the FM2023 page as an FM4 scene.  textures: {name (lower): (w, h, rgba)}.  paths: Path
    elements of straight lines as bands (Converter.path_bands; per car, the frozen dashes are built without).
    arcs: ed:Arc elements as rings (Converter.arc_segments; per car as well).  static_defaults: static texts keep
    their words as the .fbf default text (Converter.text; per car).  curves: every other Path drawn as a picture of its
    own (curve_picture; per car), shown and hidden by its storyboards like any image."""
    page = Page(page_text, paths, arcs, curves)
    if page.curve_textures:
        textures = dict(textures, **page.curve_textures)
    report = OrderedDict()
    conv = Converter(page, media, textures, report, static_defaults)
    b = conv.run()
    apply_config(b, page, set(page.bindings))
    report["converted"] = dict(conv.converted)
    report["bindings"] = {k: SEEK_BINDINGS.get(k.lower(), "-") for k in page.bindings}
    report["left out"] = dict(page.unsupported)
    report["config"] = {k: page.config.get(k) for k in ("MaxRpm", "MaxSpeed", "UseMPH", "UseDegreesF", "MaxFuel")}
    return b, report, page


def car_page(zp):
    """(page text, {texture name (lower): (w, h, rgba)}) of an FM2023 car zip."""
    import modelbin
    page, tex = None, {}
    for rel, data in modelbin.entries(str(zp), ("UI/*.xaml", "UI/textures/*.swatchbin")):
        if rel.lower().endswith(".xaml"):
            page = data.decode("utf-8-sig", "replace")
        else:
            w, h, px = modelbin.swatch_rgba(data)
            tex[rel.rsplit("/", 1)[-1].rsplit(".", 1)[0].lower()] = (w, h, bytes(px))
    if page is None:
        raise PageError(f"{zp}: no UI\\<MediaName>.xaml dash page")
    return page, tex


def car_zip(media, fm2023=None):
    fm2023 = fm2023 or DEFAULT_FM2023
    if not fm2023:
        raise PageError("no Forza Motorsport (2023) folder: pass --fm2023 <folder> (or set FM4_FM2023)")
    zp = Path(fm2023) / "media" / "pcfamily" / "cars" / f"{media.lower()}.zip"
    if not zp.is_file():
        raise PageError(f"no {zp}")
    return zp


def cmd_info(args):
    p = Path(args.input)
    if p.suffix.lower() == ".zip":
        text, tex = car_page(p)
        media = p.stem.upper()
    else:
        text, tex, media = p.read_text(encoding="utf-8-sig"), {}, p.stem.upper()
    b, report, page = convert(text, media, tex)
    print(f"page {page.width:g} x {page.height:g}; config {page.config.get('MaxRpm')} rpm max, "
          f"{len(page.storyboards)} storyboards, controllers {page.controllers}")
    for k, v in report.items():
        print(f"  {k}: {v}")
    return 0


def cmd_build(args):
    zp = car_zip(args.media, args.fm2023)
    text, tex = car_page(zp)
    b, report, page = convert(text, args.media, tex)
    files = b.build()
    probs = anark.check_built(files, args.media)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for n, d in files.items():
        (out / n).write_bytes(d)
    for k, v in report.items():
        print(f"  {k}: {v}")
    print(f"{len(files)} files into {out}" + ("" if not probs else "; PROBLEMS: " + "; ".join(probs)))
    return 1 if probs else 0


def cmd_survey(args):
    import modelbin
    root = args.fm2023 or DEFAULT_FM2023
    if not root:
        raise PageError("no Forza Motorsport (2023) folder: pass --fm2023 <folder> (or set FM4_FM2023)")
    cars = Path(root) / "media" / "pcfamily" / "cars"
    total, ok, left, notes = 0, 0, Counter(), Counter()
    bindings = Counter()
    fails = []
    for zp in sorted(cars.glob("*.zip")):
        page = next((d for r, d in modelbin.entries(str(zp), ("UI/*.xaml",))), None)
        if page is None:
            continue
        total += 1
        try:
            b, report, pg = convert(page.decode("utf-8-sig", "replace"), zp.stem.upper(), {})
            spec = b.build_spec()
            anark.build(spec)
            ok += 1
        except Exception as e:                  # noqa: BLE001 - the survey reports every failure
            fails.append(f"{zp.stem}: {type(e).__name__}: {e}")
            continue
        for k, v in report["left out"].items():
            left[re.sub(r"\(.*\)", "", k).strip()] += 1
        for n in report.get("notes", []):
            notes[re.sub(r"^\S+: ", "", re.sub(r"\{Binding \w+\}", "{Binding}", n))[:70]] += 1
        for k in report["bindings"]:
            bindings[k] += 1
    print(f"{total} pages, {ok} convert (textures not loaded in the survey)")
    print("pages leaving something out:")
    for k, v in left.most_common():
        print(f"  {v:4d}  {k}")
    print("notes:")
    for k, v in notes.most_common(20):
        print(f"  {v:4d}  {k}")
    print("seek bindings:", dict(bindings))
    for f in fails[:20]:
        print("  FAIL " + f)
    return 0 if not fails else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("input")
    p = sub.add_parser("build")
    p.add_argument("media")
    p.add_argument("out")
    p.add_argument("--fm2023")
    p = sub.add_parser("survey")
    p.add_argument("--fm2023")
    args = ap.parse_args()
    return {"info": cmd_info, "build": cmd_build, "survey": cmd_survey}[args.cmd](args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (PageError, anark.SceneError) as e:
        sys.exit(f"xamldash: {e}")
