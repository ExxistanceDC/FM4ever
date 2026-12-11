#!/usr/bin/env python3
"""FM4-style track-map images ("ribbons") for ported FM3 environments. numpy, Pillow (Tools\\py).

    python scripts\\art\\track_ribbons.py <env> [--out DIR] [--no-sheet]      env = a key of fm3env.ENVS

For every layout of the environment it draws, from the layout's AI racing line (the .geo FM3 ships and the pack
copies; the data the in-race minimap uses), the three images FM4's UI reads:

    Track_Ribbons_LG\\RIB_<name>.png      880 x 313   (track-select map)
    Mini_Track_Ribbons\\RIB_<name>.png    220 x 123
    Track_Ribbons_Kinect\\RIB_<name>.png  492 x 246

Output goes to data\\art\\fm3tracks\\<env>\\generated\\maps (REVIEW only; nothing is written to replacements\\).
A review sheet, review-sheet.png, lines FM3's map, ours and FM4's Le Mans references up.

Shape: the AI line, x to the right and AI y up the page (image y = -AI y). Checked against FM4 Le Mans' own
ribbon: its AI line (LeMans_02.geo) drawn this way covers 95 % of the reference's track pixels; any other
flip / swap covers under 20 %. Reverse layouts have their own AI line (the same road, reversed), so the start
marker's arrow points the other way. The start marker sits on waypoint 0, the start / finish line.

Style, measured from FM4's Le Mans ribbons (originals\\maps\\fm4-reference) and the author's New York template:
near-black line (9,9,9), a ~1 px white halo (alpha ~0.8), a red (225,0,12) start disc with a white ring and a white
arrow triangle. Drawn 4x supersampled, downscaled with premultiplied alpha. Margins about 8-9 % of the height; the
large map also no wider than FM4's own (BOXES: 440 of its 880 px, centred - the loading screen's LOCATION page).
"""
import argparse
import math
import os
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "data"))
sys.path.insert(0, str(ROOT / "scripts" / "tracks"))

SS = 4
LINE = (9, 9, 9)
RED = (225, 0, 12)
# folder: (width, height, line width, halo width per side, marker red diameter, ring width, margin) in output pixels
# [measured on FM4 Le Mans lemans1 / lemans2: LG line 6-7 px, red 33 px, margins 29 / 313; Kinect 5-6, 26, 21 / 246;
# mini 4, 12, 10 / 123]
SIZES = {
    "Track_Ribbons_LG": (880, 313, 6.5, 1.2, 33.0, 2.0, 29.5),
    "Mini_Track_Ribbons": (220, 123, 3.8, 0.9, 12.0, 1.1, 9.5),
    "Track_Ribbons_Kinect": (492, 246, 5.4, 1.0, 26.0, 1.6, 21.0),
}

# folder: the width (output pixels, centred) the map - line, halo and start disc - must stay inside, where
# narrower than the canvas (draw_ribbon box). The large map is the loading screen's LOCATION map: the page
# shows the 880 x 313 picture whole, so a map drawn to its full width runs over the divider and the TRACK /
# STAGE column (GitHub issue 30: Sidewinder Layout D, x ~100-1330 of 1920). FM4's own 128 Track_Ribbons_LG
# maps all lie within x 220-658, centred (the widest 439 px: rib_catalunya1; then 431, 423, 410), heights
# up to 283 [V: decoded from FM4's UI Textures.zip]. The mini and Kinect maps keep their canvas fit.
BOXES = {
    "Track_Ribbons_LG": 440.0,
}


# a stage's marker (draw_ribbon marker_on_line): how far past the start point along the
# ribbon, in disc diameters [the author's own edit of a 220 x 123 stage map, the disc 3
# px across onto the ribbon and 2 px on along it (12 px disc); 0.135 x 12 = 1.6 px]
MARKER_FORWARD = 0.135


def read_line(geo):
    """(N x 2 array of AI x, y; start tangent) of an AI .geo file."""
    from fm4track import read_mlp
    g = read_mlp(Path(geo).read_bytes())
    p = np.c_[g["fWaypointX"], g["fWaypointY"]].astype(float)
    return p


def smooth(p, k=5, closed=True):
    """Moving average; circular for a closed loop (its last point 2 m from the first), edge-padded for a stage."""
    pad = k // 2
    q = np.concatenate([p[-pad:], p, p[:pad]]) if closed else np.concatenate([p[:1].repeat(pad, 0), p, p[-1:].repeat(pad, 0)])
    ker = np.ones(k) / k
    return np.c_[np.convolve(q[:, 0], ker, "valid"), np.convolve(q[:, 1], ker, "valid")]


def draw_ribbon(p, size, ss=SS, closed=True, marker_on_line=False, box=None):
    """RGBA image (straight alpha) of the line `p` (AI x, y) at the folder's size; closed=False: a stage (an
    open line from its start, which carries the marker). box (BOXES): a width, centred, that the line with its halo and
    the start disc must also stay inside - a map that fits it, or a taller one, is drawn exactly as without it, a wider
    one at the scale that fits it (None: the canvas less its margin alone). marker_on_line (a stage): the marker moved across onto the
    line the ribbon makes where it leaves the disc (a straight line fitted to the ribbon from one to two disc radii
    from the start) and MARKER_FORWARD of its diameter on along it (its arrow as before: the start's own direction),
    so the ribbon runs straight into the bottom of the disc - as FM4's own stage maps show it; where the road bends under the disc the
    drawn start point lies off what is seen of the ribbon."""
    W, H, lw, halo, dia, ring, margin = size
    s0 = smooth(p, closed=closed)
    pts = np.c_[s0[:, 0], -s0[:, 1]]                       # screen: x right, y down = -AI y
    # start tangent: across +-8 m of the line around waypoint 0
    L = np.r_[0, np.cumsum(np.hypot(*np.diff(np.r_[pts, pts[:1]], axis=0).T))]
    n = len(pts)
    ahead = next(i for i in range(1, n) if L[i] >= 8.0)
    behind = next(i for i in range(1, n) if L[n] - L[n - i] >= 8.0)
    tan = pts[ahead] - (pts[-behind] if closed else pts[0])
    tan /= np.hypot(*tan)
    # fit: the line plus its halo inside the canvas less the margin (height first, then width)
    ext = pts.max(0) - pts.min(0)
    pad = lw / 2 + halo
    scale = min((W - 2 * margin - 2 * pad) / max(ext[0], 1e-9), (H - 2 * margin - 2 * pad) / max(ext[1], 1e-9))
    c = (pts.max(0) + pts.min(0)) / 2
    if box is not None:
        # the box: the line and its halo within box / 2 of the centre, and the start disc (its white ring) too
        half = box / 2
        fit = (half - pad) / max(np.abs(pts[:, 0] - c[0]).max(), 1e-9)
        mx = abs(pts[0, 0] - c[0])
        if mx > 1e-9:
            fit = min(fit, (half - dia / 2 - ring) / mx)
        if fit < scale:
            scale = fit
    xy = (pts - c) * scale + np.array([W / 2, H / 2])
    st = xy[0]
    if marker_on_line and not closed:
        r = dia / 2 + ring
        dist = np.hypot(*(xy - xy[0]).T)
        k0 = int(np.argmax(dist >= r)) if (dist >= r).any() else len(xy) - 1
        k1 = int(np.argmax(dist >= 2 * r)) if (dist >= 2 * r).any() else len(xy) - 1
        seg = xy[k0:k1 + 1]
        if len(seg) >= 2:
            cen = seg.mean(0)
            u = np.linalg.svd(seg - cen)[2][0]
            if u @ (seg[-1] - seg[0]) < 0:
                u = -u
            st = cen + u * ((xy[0] - cen) @ u + MARKER_FORWARD * dia)
    w2 = lambda v: v * ss
    pl = [tuple(q * ss) for q in (np.r_[xy, xy[:1]] if closed else xy)]

    def mask(width):
        m = Image.new("L", (W * ss, H * ss), 0)
        d = ImageDraw.Draw(m)
        d.line(pl, fill=255, width=max(1, round(width * ss)), joint="curve")
        r = width * ss / 2
        for q in pl[::2]:
            d.ellipse([q[0] - r, q[1] - r, q[0] + r, q[1] + r], fill=255)
        return np.asarray(m, dtype=np.float64) / 255.0
    halo_m, core_m = mask(lw + 2 * halo), mask(lw)

    def disc(radius, centre):
        m = Image.new("L", (W * ss, H * ss), 0)
        r = radius * ss
        ImageDraw.Draw(m).ellipse([centre[0] * ss - r, centre[1] * ss - r, centre[0] * ss + r, centre[1] * ss + r], fill=255)
        return np.asarray(m, dtype=np.float64) / 255.0
    ring_m, red_m = disc(dia / 2 + ring, st), disc(dia / 2, st)
    # arrow: an isosceles triangle, apex forward, centred on the disc (FM4: 0.40 x 0.45 of the red diameter)
    th, tw = 0.46 * dia, 0.42 * dia
    nrm = np.array([-tan[1], tan[0]])
    tri = [st + tan * th * 0.55, st - tan * th * 0.45 + nrm * tw / 2, st - tan * th * 0.45 - nrm * tw / 2]
    tm = Image.new("L", (W * ss, H * ss), 0)
    ImageDraw.Draw(tm).polygon([tuple(q * ss) for q in tri], fill=255)
    tri_m = np.asarray(tm, dtype=np.float64) / 255.0

    # composite, premultiplied
    col = np.zeros((H * ss, W * ss, 3))
    al = np.zeros((H * ss, W * ss))

    def over(m, rgb, a=1.0):
        nonlocal col, al
        m = m * a
        col = col * (1 - m)[..., None] + np.array(rgb, float) * m[..., None]       # premultiplied colour
        al = al * (1 - m) + m
    over(halo_m, (255, 255, 255), 0.8)
    over(core_m, LINE)
    over(ring_m, (255, 255, 255))
    over(red_m, RED)
    over(tri_m, (255, 255, 255))
    col = col.reshape(H, ss, W, ss, 3).mean((1, 3))
    al = al.reshape(H, ss, W, ss).mean((1, 3))
    rgb = np.where(al[..., None] > 1e-6, col / np.maximum(al, 1e-6)[..., None], 255.0)
    return Image.fromarray(np.dstack([np.clip(rgb + 0.5, 0, 255), np.clip(al * 255 + 0.5, 0, 255)]).astype(np.uint8), "RGBA")


def layouts(cfg, fm3env):
    """[(stem, AI .geo path, reverse, ribbon)] of an fm3env ENVS entry."""
    import fm3track
    from fm3track import ci
    env = fm3env.src_env(cfg)
    out = []
    for tid, (rib, _base, rev) in cfg["tracks"].items():
        geo = ci(cfg["fm3"], "AI", "Tracks", fm3track.ai_name(env, rib, rev) + ".geo")
        mini = cfg.get("host_track_cols", {}).get("MiniRibbonPath")
        stem = Path(mini.replace("\\", "/")).stem if mini else f"RIB_{cfg['thumb']}{rib + 1}"
        out.append((stem, geo, rev, rib, tid))
    return out


def stage_range(tid, cfg=None):
    """(StartLine, FinishLine) lap fractions of FM3 track `tid` (a stage: RibbonConfiguration 2), else None. The
    rows are FM3's disc's, plus an FM3 pack's db patch (cfg["fm3_db"], Sidewinder's)."""
    import fm3track
    r = fm3track.fm3_ro((cfg or {}).get("fm3_db")).execute(
        "SELECT StartLine, FinishLine, RibbonConfiguration FROM Tracks WHERE id=?", (tid,)).fetchone()
    return (r[0], r[1]) if r and r[2] == 2 else None


def cut(p, a, b):
    """The part of the closed line p from lap fraction a to b (b < a: across the start line)."""
    L = np.r_[0, np.cumsum(np.hypot(*np.diff(p, axis=0).T))]
    f = L / L[-1]
    if a <= b:
        return p[(f >= a) & (f <= b)]
    return np.r_[p[f >= a], p[f <= b]]


def review_sheet(cfg, art, items, gen, dest):
    """FM3's map | ours mini | ours LG | ours Kinect per layout, FM4's Le Mans references and the author's template on top."""
    maps = art / "originals" / "maps"
    ref = maps / "fm4-reference"
    bg = (150, 165, 185, 255)

    def load(p):
        return Image.open(p).convert("RGBA") if p and Path(p).is_file() else None
    top = [("FM4 Le Mans LG", load(ref / "track_ribbons_lg__rib_lemans2.png")),
           ("FM4 Le Mans mini", load(ref / "mini_track_ribbons__rib_lemans2.png")),
           ("Author's template (mini)", load(art / "replacements" / "mini_track_ribbons__RIB_NewYork1.png"))]
    rows = []
    t3 = cfg.get("fm3_rib_thumb", cfg.get("fm3_thumb"))           # FM3's own art name, where the thumb is new
    for stem, _geo, rev, rib, tid in items:
        fm3 = load(maps / f"mini_track_ribbons__{stem}.png") or (t3 and load(maps / f"mini_track_ribbons__RIB_{t3}{rib + 1}.png"))
        rows.append((f"{stem}  (track {tid}{', reverse' if rev else ''})",
                     [("FM3 map", fm3)] + [(f"ours {k}", load(gen / k / f"{stem}.png")) for k in
                                           ("Mini_Track_Ribbons", "Track_Ribbons_LG", "Track_Ribbons_Kinect")]))
    pad, lab = 12, 18
    W = 880 + 220 + 492 + 220 + 5 * pad
    rowh = [max([im.size[1] for _n, im in r if im] + [1]) + lab + pad for _t, r in rows]
    Ht = max([im.size[1] for _n, im in top if im] + [1]) + lab + pad
    sheet = Image.new("RGBA", (W, Ht + sum(rowh) + pad), bg)
    d = ImageDraw.Draw(sheet)
    x = pad
    for n, im in top:
        d.text((x, 4), n, fill=(0, 0, 0, 255))
        if im:
            sheet.alpha_composite(im, (x, lab))
            x += im.size[0] + pad
    y = Ht
    for (title, r), h in zip(rows, rowh):
        d.text((pad, y + 2), title, fill=(0, 0, 0, 255))
        x = pad
        for n, im in r:
            if im:
                if x > pad:
                    d.text((x, y + 2), n, fill=(0, 0, 0, 255))
                sheet.alpha_composite(im if im.mode == "RGBA" else im.convert("RGBA"), (x, y + lab))
                x += im.size[0] + pad
        y += h
    sheet.convert("RGB").save(dest)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("env", help="key of fm3env.ENVS (newyork, lemansbugatti, ...)")
    ap.add_argument("--out", help="output folder (default data\\art\\fm3tracks\\<env>\\generated\\maps)")
    ap.add_argument("--no-sheet", action="store_true")
    a = ap.parse_args(argv)
    import fm3env
    cfg = fm3env.ENVS[a.env]
    art = fm3env.art_dir(cfg)
    gen = Path(a.out) if a.out else art / "generated" / "maps"
    items = layouts(cfg, fm3env)
    for stem, geo, rev, rib, tid in items:
        p = read_line(geo)
        sr = stage_range(tid, cfg)
        if sr:
            p = cut(p, *sr)
        for folder, size in SIZES.items():
            (gen / folder).mkdir(parents=True, exist_ok=True)
            draw_ribbon(p, size, closed=not sr, box=BOXES.get(folder)).save(gen / folder / f"{stem}.png")
        print(f"{stem}: track {tid}, {geo.name}, {len(p)} waypoints{', reverse' if rev else ''}")
    if not a.no_sheet:
        review_sheet(cfg, art, items, gen, gen / "review-sheet.png")
        print(f"review sheet: {gen / 'review-sheet.png'}")
    print(f"images in {gen}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
