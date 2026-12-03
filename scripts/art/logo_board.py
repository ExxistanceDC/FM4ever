"""logo_board.py - the four Tokyo Circuit boards that hold FM4 / Xbox 360 logos, rebuilt on the player's PC.

The player rebuilt the boards in Photoshop from FM4's own Disc 1 textures (data\\art\\fm1tracks\\tokyo\\rebuilt-boards, out of git,
never shipped): each "Recipe N" layer is a straight scale of a source texture, centred, with the sides filled and the seams healed by
hand. The art can be computed again from the player's own FM4 files; the fill and the healing cannot, so they ship as a patch:

    a layer's patch   RGB: (the layer's pixel - the computed picture) modulo 256, outside the art only (0 on the art); A: the
                      layer's alpha, the player's work at the rims. Past the source's edges the computed picture repeats their
                      pixels: a mirror image would reach the art, and the patch would then hold it in reverse.
    the plate         the player's painted pixels under the layers that still show (RGB, A 255 where painted)
    the sheet         (at 2x) the rest of the sheet as a residual over FM1's texture (sign_patch), with the layers and the
                      earlier logos masked out

All sizes and offsets are fitted to the PSD by `fit` (developer side, `fm1env.py stage-art`) and travel in patches.json. Every sum
is in integers (the weights rounded to 1 / 65536, from additions, multiplications and divisions only), so the result doesn't depend on
the numpy build or the CPU. The 1x kernel is the cubic with a = -1.5, widened for a shrink, the closest found to the player's pictures.

The 2x picture of a layer: the 1x layer enlarged (a = -0.5), plus the detail of the source at 2x (the source at 2x less its 1x
picture enlarged) over the art's box (the art and at least the drawn source less its outer 7 %, whose marks the player's healing
removed). On the art that gives the source at 2x itself; on the margins only the player's pixels, enlarged.

14. numpy only (Pillow only for the JPEG source).
"""
import hashlib
import io

import numpy as np

# Where the art is, under the FM4 game folder: an entry of a track's bin.zip (with a crop) or a picture in the disc's nxeart package
SOURCES = {
    "laguna": {"archive": ("media", "tracks", "LagunaSeca", "bin.zip"), "entry": "_0x000005bd", "crop": (0, 512, 512, 768)},
    "amalfi": {"archive": ("media", "tracks", "AmalfiGP", "bin.zip"), "entry": "_0x00000265"},
    "crown": {"archive": ("media", "tracks", "CrownJewel", "bin.zip"), "entry": "_0x000000f3"},
    "nxeslot": {"package": "nxeart", "entry": "nxeslot.jpg"},
}
# The boards as the player made them. Layer name: (source, starting drawn width, height, x, y in the layer, poster). A poster has no
# fill: the layer is all art. The fit (stage-art) starts here; "plate": the PSD's layer holding the player's paint under the layers.
BOARDS = {
    # plain: the Microsoft Game Studios board
    "s4_l14_c": {"plate": "Layer 0 copy", "plain": ((142, 280, 256, 342),), "layers": {
        "Recipe 1": ("nxeslot", 120, 91, 0, 0, True), "Recipe 2": ("nxeslot", 120, 91, 0, 0, True),
        "Recipe 3": ("nxeslot", 67, 51, 0, 0, True), "Recipe 4": ("amalfi", 115.9, 57.9, 20.2, 3.3, False),
        "Recipe 5": ("amalfi", 87.85, 43.15, -0.31, 0.05, False)}},
    # plain: the rest of the sheet at FM1's own, enlarged, here (x0, y0, x1, y1): FM1's Forza banner back would show in the patch
    "race_forza_sign": {"layers": {"Recipe 1": ("laguna", 256, 127, 0, 0, False)}, "plain": ((68, 143, 182, 242),)},
    "s5_sign_bb": {"layers": {
        "Recipe 1": ("laguna", 187.7, 93.7, 33.0, 2.15, False), "Recipe 2": ("laguna", 187.9, 93.7, 32.0, 2.13, False),
        "Recipe 4": ("laguna", 178.4, 57.0, 30.5, 1.35, False), "Recipe 4 copy": ("laguna", 193.4, 57.0, 33.0, 1.35, False)}},
    "bldg_s5_l10_billboard": {"layers": {"Recipe 1": ("crown", 102.8, 51.9, 8.2, 2.2, False)}},
}
KERNEL_A = -1.5         # the art
ENLARGE_A = -0.5        # the player's pixels at 2x
FP = 16                 # fraction bits of a weight
EDGE = 0.07             # the outer part of a drawn source: its edge marks are not art
FEATHER = 4             # 2x pixels: the source's detail fades out over these, past the art's rectangle
ART_LEVEL = 28          # levels from the background that make a pixel art
KEEP_OFF = 2            # 1x pixels between the art and the patch
GROW = 3                # 1x pixels art may reach into the outer EDGE
EDGE_LINE = 3           # 1x pixels of the drawn source's rim that are never art
BOX_RIM = 6             # 1x pixels of the drawn source's rim outside the art's box, at the least: its edge lines stay out of the detail


# -- reading the sources ----------------------------------------------------------------------------------------------
def pixels_sha1(a):
    return hashlib.sha1(np.ascontiguousarray(a).tobytes()).hexdigest()


def read_source(game, sid, ci, hf, fzip, stfs):
    """The source's RGB uint8 array from the FM4 game folder `game`. Raises if it isn't there. `ci`: a case-insensitive path join."""
    from PIL import Image
    s = SOURCES[sid]
    if "package" in s:
        pkg = stfs.Stfs(ci(game, s["package"]))
        for i, e in enumerate(pkg.entries):
            if e["name"].lower() == s["entry"] and not e["dir"]:
                return np.asarray(Image.open(io.BytesIO(pkg.open_entry(i).read(e["size"]))).convert("RGB")).copy()
        raise KeyError(s["entry"])
    z = fzip.FZip(str(ci(game, *s["archive"])))
    try:
        info = {i.filename.lower(): i for i in z.infos()}
        t = hf.read_bix_bytes(z.read(info[s["entry"] + ".bix"], check=False), z.read(info[s["entry"] + "_b.bix"], check=False))
    finally:
        z.close()
    xds, (bpb, _) = hf.xds, hf.BLOCK[t["format"]]
    w, h = t["width"], t["height"]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    base = bytes(xds.endian_swap(t["base"], t["endian"]))
    need = xds.align(wb, 32) * xds.align(hb, 32) * bpb
    img = hf.decode_level(t["format"], w, h, xds.untile(base + bytes(max(0, need - len(base))), wb, hb, xds.align(wb, 32), bpb))[..., :3]
    if "crop" in s:
        x0, y0, x1, y1 = s["crop"]
        img = img[y0:y1, x0:x1]
    return np.array(img)


# -- the resampler ----------------------------------------------------------------------------------------------------
def _cubic(t, a):
    t = np.abs(t)
    t2, t3 = t * t, t * t * t
    return np.where(t < 1, (a + 2) * t3 - (a + 3) * t2 + 1, np.where(t < 2, a * t3 - 5 * a * t2 + 8 * a * t - 4 * a, 0.0))


def _weights(n_out, n_in, scale, off, a):
    """Per output pixel (centre i + 0.5): source indices, held at the source's edges, and integer weights summing to 1 << FP."""
    ratio = 1.0 / scale
    width = max(1.0, ratio)
    out = []
    for i in range(n_out):
        c = (i + 0.5 - off) * ratio - 0.5
        ix = np.arange(int(np.floor(c - 2 * width)), int(np.ceil(c + 2 * width)) + 1)
        w = _cubic((ix - c) / width, a)
        q = np.rint(w / w.sum() * (1 << FP)).astype(np.int64)
        q[np.argmax(q)] += (1 << FP) - int(q.sum())
        out.append((np.clip(ix, 0, n_in - 1), q))
    return out


def draw(src, out_w, out_h, w, h, ox, oy, a=KERNEL_A):
    """`src` (uint8, h x w [x c]) drawn at w x h with its corner at (ox, oy), in an out_w x out_h picture, uint8."""
    sh, sw = src.shape[:2]
    s = src.astype(np.int64)
    kx, ky = _weights(out_w, sw, w / sw, ox, a), _weights(out_h, sh, h / sh, oy, a)
    tail = (1,) * (src.ndim - 2)
    tmp = np.stack([(s[:, i] * q.reshape((1, -1) + tail)).sum(axis=1) for i, q in kx], axis=1)
    res = np.stack([(tmp[i] * q.reshape((-1, 1) + tail)).sum(axis=0) for i, q in ky], axis=0)
    return np.clip((res + (1 << (2 * FP - 1))) >> (2 * FP), 0, 255).astype(np.uint8)


def enlarge(a):
    """Twice the size, from these pixels alone."""
    h, w = a.shape[:2]
    return draw(a, 2 * w, 2 * h, 2 * w, 2 * h, 0, 0, ENLARGE_A)


def blend(under, over, alpha):
    """`over` on `under` (uint8, h x w x 3) by `alpha` (uint8, h x w)."""
    al = alpha.astype(np.int32)[..., None]
    return ((under.astype(np.int32) * (255 - al) + over.astype(np.int32) * al + 127) // 255).astype(np.uint8)


def _inner(th, tw, w, h, ox, oy, rim=3):
    """(x0, y0, x1, y1), 1x pixels of the layer: the drawn source without its outer EDGE, at least `rim`. x1, y1 exclusive."""
    x0, x1 = max(0, int(np.ceil(ox - 0.5))), min(tw, int(np.ceil(ox + w - 0.5)))
    y0, y1 = max(0, int(np.ceil(oy - 0.5))), min(th, int(np.ceil(oy + h - 0.5)))
    mx, my = max(rim, int(round((x1 - 1 - x0) * EDGE))), max(rim, int(round((y1 - 1 - y0) * EDGE)))
    return x0 + mx, y0 + my, x1 - mx, y1 - my


def _detail_mask(th, tw, box):
    """2x picture, 0..256: 256 inside the box (1x), down to 0 over FEATHER 2x pixels past it."""
    def ramp(n, lo, hi):
        i = np.arange(n, dtype=np.int64)
        d = np.maximum(np.maximum(2 * lo - i, i + 1 - 2 * hi), 0)
        return np.clip(256 - d * 256 // (FEATHER + 1), 0, 256)
    return ramp(2 * th, box[1], box[3])[:, None] * ramp(2 * tw, box[0], box[2])[None, :] // 256


def layer_pictures(src, patch, d, poster, box=None):
    """(1x, 2x) RGB uint8 pictures of a layer: `src` the source, `patch` its RGBA patch (uint8), `d` [w, h, x, y], `box` the art's box
    (x0, y0, x1, y1) in the layer, 1x."""
    th, tw = patch.shape[:2]
    r1 = draw(src, tw, th, *d)
    d2 = [2.0 * v for v in d]
    r2 = draw(src, 2 * tw, 2 * th, *d2)
    if poster:
        return r1, r2
    t1 = (r1.astype(np.int16) + patch[..., :3]).astype(np.uint8)        # uint8 wrap: modulo 256
    m = _detail_mask(th, tw, box)[..., None]
    base = enlarge(t1).astype(np.int32)
    detail = r2.astype(np.int32) - enlarge(r1).astype(np.int32)
    return t1, np.clip(base + (detail * m + 128) // 256, 0, 255).astype(np.uint8)


def _clip_box(left, top, tw, th, W, H, k):
    """(board slice, layer slice) of a layer at board x, y (1x) in a board W x H, both scaled by k."""
    x0, y0, x1, y1 = max(left, 0) * k, max(top, 0) * k, min(left + tw, W) * k, min(top + th, H) * k
    sx, sy = x0 - left * k, y0 - top * k
    return (slice(y0, y1), slice(x0, x1)), (slice(sy, sy + y1 - y0), slice(sx, sx + x1 - x0))


def composite(fm1, layers, sources, plate=None, sheet2=None):
    """(1x, 2x) RGB uint8 boards. `fm1`: FM1's board, RGB. `layers`: bottom first, [{"patch": RGBA array, "source", "draw", "poster",
    "box", "left", "top"}]. `plate`: RGBA (A 255 where painted) or None. `sheet2`: the sheet at 2x without the layers, or None for `fm1`
    enlarged."""
    H, W = fm1.shape[:2]
    base = fm1.copy()
    if plate is not None:
        base[plate[..., 3] > 0] = plate[..., :3][plate[..., 3] > 0]
    out1 = base.copy()
    big = enlarge(base)
    out2 = big.copy() if sheet2 is None else sheet2.copy()
    if plate is not None and sheet2 is not None:
        out2 = blend(out2, big, enlarge(plate[..., 3]))
    for l in layers:
        p = l["patch"]
        t1, t2 = layer_pictures(sources[l["source"]], p, l["draw"], l["poster"], l.get("box"))
        a1, a2 = p[..., 3], enlarge(p[..., 3])
        th, tw = p.shape[:2]
        reg, sub = _clip_box(l["left"], l["top"], tw, th, W, H, 1)
        out1[reg] = blend(out1[reg], t1[sub], a1[sub])
        reg, sub = _clip_box(l["left"], l["top"], tw, th, W, H, 2)
        out2[reg] = blend(out2[reg], t2[sub], a2[sub])
    return out1, out2


# -- developer side: from the PSD -------------------------------------------------------------------------------------
def dilate(m, n):
    for _ in range(n):
        o = m.copy()
        o[1:] |= m[:-1]
        o[:-1] |= m[1:]
        o[:, 1:] |= m[:, :-1]
        o[:, :-1] |= m[:, 1:]
        m = o
    return m


def _covered(th, tw, w, h, ox, oy):
    cx, cy = np.arange(tw) + 0.5, np.arange(th) + 0.5
    return ((cx >= ox) & (cx < ox + w))[None, :] & ((cy >= oy) & (cy < oy + h))[:, None]


def art_mask(r, a, d):
    """The pixels of the computed picture `r` that are art: away from the background's colour, inside the drawn source, where the
    layer is opaque, and inside the drawn source less its outer EDGE or within GROW pixels of what is (marks that lie only in the
    outer part are not art; a letter that starts there is)."""
    th, tw = r.shape[:2]
    cov, opaque = _covered(th, tw, *d), a > 250
    bg = np.median(r[cov & opaque], axis=0)
    x0, y0, x1, y1 = _inner(th, tw, *d)
    inner = np.zeros_like(cov)
    inner[y0:y1, x0:x1] = True
    cand = dilate(np.abs(r.astype(np.int16) - bg).max(axis=2) > ART_LEVEL, 1) & cov & opaque
    ys, xs = np.nonzero(cov)
    away = np.zeros_like(cov)       # the source's last rows and columns stay out: its edge lines run along them
    away[ys.min() + EDGE_LINE:ys.max() + 1 - EDGE_LINE, xs.min() + EDGE_LINE:xs.max() + 1 - EDGE_LINE] = True
    cand &= away
    art = cand & inner
    for _ in range(GROW):
        art = dilate(art, 1) & cand
    return art


def fit(src, t, start):
    """[w, h, x, y] closest to the layer `t` (RGBA) on its art, from `start`: coordinate descent, halving steps."""
    th, tw = t.shape[:2]
    q = [float(v) for v in start]
    am = art_mask(draw(src, tw, th, *q), t[..., 3], q)
    rgb = t[..., :3].astype(np.float64)

    def err(p):
        return float(np.sqrt(((draw(src, tw, th, *p).astype(np.float64) - rgb)[am] ** 2).mean()))
    e = err(q)
    steps = [1.0, 1.0, 0.5, 0.5]
    for _ in range(5):
        for i in range(4):
            for sign in (-1, 1):
                while True:
                    n = list(q)
                    n[i] += sign * steps[i]
                    f = err(n)
                    if f < e - 1e-3:
                        q, e = n, f
                    else:
                        break
        steps = [s * 0.5 for s in steps]
    return [round(v, 3) for v in q], e


def recipe_layers(psd, short):
    """The PSD's Recipe layers bottom first, as BOARDS names them. A Recipe layer not in BOARDS, or one missing, stops here."""
    want = BOARDS[short]["layers"]
    found = [l for l in psd["layers"] if l["name"] in want]
    other = [l["name"] for l in psd["layers"] if l["name"].startswith("Recipe") and l["name"] not in want]
    missing = set(want) - {l["name"] for l in found}
    if other or missing or len(found) != len(want):
        raise ValueError(f"{short}: layers not as BOARDS says: unknown {other}, missing {sorted(missing)}")
    for l in found:
        if l["blend"] != "norm" or l["opacity"] != 255 or not l["visible"]:
            raise ValueError(f"{short} {l['name']}: {l['blend']}, opacity {l['opacity']}, visible {l['visible']}: not a plain layer")
    return found


def make_patches(psd, short, fm1, sources, fit_layers=True):
    """(layers for `composite`, plate RGBA or None, keep-out mask (board, 1x), notes) of the player's PSD."""
    H, W = fm1.shape[:2]
    spec = BOARDS[short]
    out, notes = [], []
    keep_all = np.zeros((H, W), bool)
    for l in recipe_layers(psd, short):
        t = l["rgba"]
        sid, w, h, ox, oy, poster = spec["layers"][l["name"]]
        src = sources[sid]
        th, tw = t.shape[:2]
        d = [float(w), float(h), float(ox), float(oy)]
        e = None
        if not poster and fit_layers:
            d, e = fit(src, t, d)
        r = draw(src, tw, th, *d)
        if poster:
            keepout = _covered(th, tw, *d) & (t[..., 3] > 250)
            delta = np.zeros((th, tw, 3), np.uint8)
        else:
            keepout = dilate(art_mask(r, t[..., 3], d), KEEP_OFF)
            delta = (t[..., :3].astype(np.int16) - r.astype(np.int16)).astype(np.uint8)
            delta[keepout | (t[..., 3] == 0)] = 0
        patch = np.dstack([delta, t[..., 3]])
        ys, xs = np.nonzero(keepout)
        box = list(_inner(th, tw, *d, rim=BOX_RIM))
        if len(xs):
            box = [min(box[0], int(xs.min())), min(box[1], int(ys.min())), max(box[2], int(xs.max()) + 1), max(box[3], int(ys.max()) + 1)]
        out.append({"name": l["name"], "patch": patch, "source": sid, "draw": d, "poster": poster, "box": box, "left": l["left"],
                    "top": l["top"], "keepout": keepout})
        reg, sub = _clip_box(l["left"], l["top"], tw, th, W, H, 1)
        keep_all[reg] |= keepout[sub]
        notes.append(f"{l['name']}: {sid}, drawn {d[0]:.2f} x {d[1]:.2f} at {d[2]:.2f}, {d[3]:.2f}"
                     + (f", art rms {e:.2f}" if e is not None else "") + f"; art pixels {int(keepout.sum())}, patch pixels "
                     + (f"{int((~keepout & (t[..., 3] > 0)).sum())}" if not poster else "0"))
    plate = None
    if spec.get("plate"):
        painted = next(l for l in psd["layers"] if l["name"] == spec["plate"])["rgba"]
        if painted.shape[:2] != (H, W):
            raise ValueError(f"{short}: the plate isn't the size of the board")
        shows = (painted[..., :3] != fm1).any(axis=2) & (painted[..., 3] == 255)
        for l in out:
            th, tw = l["patch"].shape[:2]
            reg, sub = _clip_box(l["left"], l["top"], tw, th, W, H, 1)
            shows[reg] &= l["patch"][..., 3][sub] < 255
        plate = np.dstack([np.where(shows[..., None], painted[..., :3], 0).astype(np.uint8), np.where(shows, 255, 0).astype(np.uint8)])
        notes.append(f"plate: {int(shows.sum())} pixels")
    return out, plate, keep_all, notes


def sheet_mask(short, layers, plate, old_edit, fm1, reach=3):
    """1x bool: what the sheet's residual must not hold: every layer, the plate, whatever the earlier logo edit changed in FM1's board,
    BOARDS' "plain" boxes, with `reach` pixels round them (the upscale's own reach)."""
    H, W = fm1.shape[:2]
    m = np.abs(old_edit.astype(np.int16) - fm1.astype(np.int16)).max(axis=2) > 8
    for x0, y0, x1, y1 in BOARDS[short].get("plain", ()):
        m[y0:y1, x0:x1] = True
    for l in layers:
        th, tw = l["patch"].shape[:2]
        reg, sub = _clip_box(l["left"], l["top"], tw, th, W, H, 1)
        m[reg] |= l["patch"][..., 3][sub] > 0
    if plate is not None:
        m |= plate[..., 3] > 0
    return dilate(m, reach)
