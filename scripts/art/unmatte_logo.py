"""unmatte_logo.py - FM3 track logos (drawn on opaque white) to clean RGBA for FM4.

  python unmatte_logo.py unmatte <in.png> <out.png> [--crop x0,y0,x1,y1]
  python unmatte_logo.py unmatte-flood <in.png> <out.png> [--crop x0,y0,x1,y1]   (white inner ink: Sidewinder)
  python unmatte_logo.py place <in.png> <out.png> <w>x<h>       (the ink box centred at 1:1)
  python unmatte_logo.py scale <in.png> <out.png> <w>x<h>
  python unmatte_logo.py sheet <out.png> <img.png>...

FM3's UI logos are anti-aliased ink on white. Cutting them out with a selection keeps the edge pixels'
white blend (a "white matte"), which shows as a light halo on FM4's dark panels. "unmatte" recovers each
pixel's coverage and pure ink colour instead. FM3's logos are a dark outline ink D around lighter
inner inks, which (checked on New York: 3 of 600 light pixels) never touch the white, so:
  - coverage a = the projection of white - C on white - D;
  - the edge zone: the background (min channel >= 240, or a <= 0.15 - narrow gaps never reach white
    in FM3's block-compressed art) and 2 px around it. There a is the alpha, clamped to 0..1
    (>= 0.95 is 1, <= 0.03 is 0); colour (C - (1 - a) * white) / a where a >= 0.5,
    else D (the division amplifies the source's block-compression noise); a zone pixel within 16 of
    the inner ink L (the commonest light colour away from the edge) and joined to the inner light
    areas (grown 2 px) stays opaque;
  - everything further in: opaque, its own colour;
  - fully transparent pixels are written black, as FM4's own logos are.
"scale" fits an RGBA image into w x h (centred, transparent around) with premultiplied Lanczos, so no
dark or light fringe. "sheet" puts images on FM4's dark panel colours at 1x and 3x for checking.
logo_set() makes a ported track's three logo sizes from FM3's own logo in one go, as they were made by hand
with these commands: FM4ever Setup makes them on the player's PC from the
player's FM3 disc (fm3env.py ENVS "logo"), so FM3's art never ships.
numpy + PIL only.
"""
import sys
import numpy as np
from PIL import Image

WHITE = np.array([255.0, 255.0, 255.0])


def _shifts(r=1):
    return [(dy, dx) for dy in range(-r, r + 1) for dx in range(-r, r + 1) if dy or dx]


def _shift(a, dy, dx, fill):
    """a shifted by (dy, dx), edges filled with fill."""
    out = np.full_like(a, fill)
    h, w = a.shape[:2]
    out[max(dy, 0):h + min(dy, 0), max(dx, 0):w + min(dx, 0)] = a[max(-dy, 0):h + min(-dy, 0), max(-dx, 0):w + min(-dx, 0)]
    return out


def _ink(rgb, sel):
    """The most common colour among the selected pixels."""
    px = np.round(rgb[sel]).astype(int)
    cols, cnt = np.unique(px, axis=0, return_counts=True)
    return cols[cnt.argmax()].astype(np.float64)


def unmatte(rgb):
    """rgb: H x W x 3 float (ink on white). Returns (H x W x 4 uint8, outline ink, inner ink)."""
    D = _ink(rgb, rgb.min(axis=2) < 128)
    d = WHITE - D
    a = np.clip(((WHITE - rgb) * d).sum(axis=2) / (d * d).sum(), 0.0, 1.0)
    # the background: white, or nearly (narrow gaps never reach white in the block-compressed source)
    bg = (rgb.min(axis=2) >= 240) | (a <= 0.15)
    zone = np.zeros_like(bg)
    for dy, dx in _shifts(2):
        zone |= _shift(bg, dy, dx, False)
    zone |= bg
    inner = ~zone
    L = _ink(rgb, inner & (rgb.min(axis=2) >= 128))
    # the lighter inner ink is drawn inside the outline: near the white it is still opaque, but only grown
    # from the inner light areas (a 40 % blend of D on white is within 16 of L as well)
    near_l = zone & (np.linalg.norm(rgb - L, axis=2) < 16)
    lit = inner & (np.linalg.norm(rgb - L, axis=2) < 16)
    for _ in range(2):
        grow = np.zeros_like(lit)
        for dy, dx in _shifts():
            grow |= _shift(lit, dy, dx, False)
        lit |= grow & near_l
    inner |= lit & zone
    a = np.where(inner, 1.0, a)
    a[a >= 0.95] = 1.0
    a[a <= 0.03] = 0.0
    col = (rgb - (1.0 - a[..., None]) * WHITE) / np.maximum(a[..., None], 1e-6)
    col = np.where((a >= 0.5)[..., None], col, D)
    col = np.clip(col, 0, 255)
    col[a == 0] = 0
    out = np.dstack([col, a * 255.0])
    return np.round(out).astype(np.uint8), D, L


def unmatte_flood(rgb, light=235.0, core=40.0):
    """For logos whose inner ink is white too (Sidewinder: white letters in a black outline). rgb: H x W x 3 float
    (ink on white). The background is only what is reached from the image border: near-white pixels (min channel >=
    `light`) flooded from the border, then grown through every pixel lighter than the outline's core (min channel >
    `core`), so the anti-aliased edges and the fading speed streak (black / yellow fading into the white) are reached
    while the white letters behind their dark outline are not. There each pixel is unblended from white with the least
    alpha that keeps its ink in range (a = 1 - min channel / 255: black and yellow inks come back pure); everything
    else is opaque, its own colour. Fully transparent pixels are written black. Returns (H x W x 4 uint8, reached)."""
    from collections import deque
    h, w = rgb.shape[:2]
    mn = rgb.min(axis=2)
    seen = np.zeros((h, w), bool)
    q = deque()
    for y in range(h):
        for x in (0, w - 1):
            if mn[y, x] >= light and not seen[y, x]:
                seen[y, x] = True
                q.append((y, x))
    for x in range(w):
        for y in (0, h - 1):
            if mn[y, x] >= light and not seen[y, x]:
                seen[y, x] = True
                q.append((y, x))
    while q:
        y, x = q.popleft()
        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            yy, xx = y + dy, x + dx
            if 0 <= yy < h and 0 <= xx < w and not seen[yy, xx] and mn[yy, xx] > core:
                seen[yy, xx] = True
                q.append((yy, xx))
    a = np.where(seen, 1.0 - mn / 255.0, 1.0)
    a[a <= 0.03] = 0.0
    col = (rgb - (1.0 - a[..., None]) * WHITE) / np.maximum(a[..., None], 1e-6)
    col = np.clip(col, 0, 255)
    col[a == 0] = 0
    return np.round(np.dstack([col, a * 255.0])).astype(np.uint8), seen


def scale(img, w, h):
    """img (RGBA) fitted into w x h, premultiplied Lanczos, centred, transparent around."""
    iw, ih = img.size
    s = min(w / iw, h / ih)
    im = img.convert("RGBa").resize((max(1, round(iw * s)), max(1, round(ih * s))), Image.LANCZOS).convert("RGBA")
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.paste(im, ((w - im.size[0]) // 2, (h - im.size[1]) // 2))
    return out


def ink_box(img):
    """The box of the pixels with alpha over 8 (the art without its faintest fringe)."""
    return img.getchannel("A").point(lambda v: 255 if v > 8 else 0).getbbox()


def place(img, w, h):
    """The art's ink box at 1:1, centred in a transparent w x h canvas (FM4's large logos: no resampling)."""
    art = img.crop(ink_box(img))
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.paste(art, ((w - art.width) // 2, (h - art.height) // 2))
    return out


def clear_transparent(img):
    """Fully transparent pixels written black (premultiplied resizing leaves near-black colour there)."""
    a = np.asarray(img.convert("RGBA")).copy()
    a[a[..., 3] == 0] = 0
    return Image.fromarray(a, "RGBA")


# FM4's logo sizes: Track_Logos 220x123 (the art at 1:1), Track_Logos_Kinect 492x246 (at 2x)
LARGE = (220, 123)
KINECT = (492, 246)


def logo_set(src, recipe):
    """FM4's three logo sizes from FM3's logo `src` (ink on opaque white, e.g. L_TRK_NewYork 220x184), as the ported
    tracks' logos were made: {"Track_Logos" | "Track_Logos_SM" | "Track_Logos_Kinect": RGBA image}. recipe:
      unmatte  "plain" (unmatte: New York) or "flood" (unmatte_flood: Sidewinder's white letters)
      small    the small logo's canvas (w, h): the large art's ink box scaled to w - 10 wide (premultiplied
               Lanczos, as `scale`), at x 5 and centred in h, like FM4's small logos (x 5-126)
      kinect   "frame" (the whole large logo scaled into 492x246, as `scale`) or "ink" (the ink box at 2x,
               centred)
      clear_transparent  fully transparent pixels of the small and Kinect sizes written black
    New York's and Sidewinder's come out pixel for pixel as
    the hand-made ones (checked)."""
    rgb = np.asarray(src.convert("RGB"), dtype=np.float64)
    clean = unmatte_flood(rgb)[0] if recipe["unmatte"] == "flood" else unmatte(rgb)[0]
    large = place(Image.fromarray(clean, "RGBA"), *LARGE)
    ink = large.crop(ink_box(large))
    sw, sh = recipe["small"]
    small = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
    small.paste(scale(ink, sw - 10, sh), (5, 0))
    if recipe["kinect"] == "ink":
        big = scale(ink, ink.width * 2, ink.height * 2)
        kinect = Image.new("RGBA", KINECT, (0, 0, 0, 0))
        kinect.paste(big, ((KINECT[0] - big.width) // 2, (KINECT[1] - big.height) // 2))
    else:
        kinect = scale(large, *KINECT)
    if recipe.get("clear_transparent"):
        small, kinect = clear_transparent(small), clear_transparent(kinect)
    return {"Track_Logos": large, "Track_Logos_SM": small, "Track_Logos_Kinect": kinect}


# FM4's menu / loading panels run from near black to a dark slate; a mid grey shows a dark fringe too
PANELS = [(0, 0, 0), (30, 34, 40), (60, 66, 74), (128, 128, 128)]


def sheet(paths, out):
    ims = [Image.open(p).convert("RGBA") for p in paths]
    rows = []
    for bg in PANELS:
        for k in (1, 3):
            row = [i.resize((i.width * k, i.height * k), Image.NEAREST) for i in ims]
            c = Image.new("RGBA", (sum(r.width + 8 for r in row), max(r.height for r in row) + 8), bg + (255,))
            x = 4
            for r in row:
                c.alpha_composite(r, (x, 4))
                x += r.width + 8
            rows.append(c)
    s = Image.new("RGB", (max(r.width for r in rows), sum(r.height for r in rows)))
    y = 0
    for r in rows:
        s.paste(r.convert("RGB"), (0, y))
        y += r.height
    s.save(out)


def main(argv):
    cmd = argv[0]
    if cmd == "unmatte":
        img = Image.open(argv[1]).convert("RGB")
        if "--crop" in argv:
            img = img.crop(tuple(int(v) for v in argv[argv.index("--crop") + 1].split(",")))
        out, D, L = unmatte(np.asarray(img, dtype=np.float64))
        Image.fromarray(out, "RGBA").save(argv[2])
        print(f"{argv[2]}: outline ink {tuple(int(v) for v in D)}, inner ink {tuple(int(v) for v in L)}")
    elif cmd == "unmatte-flood":
        img = Image.open(argv[1]).convert("RGB")
        if "--crop" in argv:
            img = img.crop(tuple(int(v) for v in argv[argv.index("--crop") + 1].split(",")))
        out, seen = unmatte_flood(np.asarray(img, dtype=np.float64))
        Image.fromarray(out, "RGBA").save(argv[2])
        print(f"{argv[2]}: {int(seen.sum())} pixels reached from the border, {int((out[..., 3] == 255).sum())} opaque")
    elif cmd == "place":
        # the clean art at 1:1 in a w x h canvas, its ink box centred (FM4's large logos: no resampling)
        img = Image.open(argv[1]).convert("RGBA")
        w, h = (int(v) for v in argv[3].lower().split("x"))
        box = ink_box(img)
        aw, ah = box[2] - box[0], box[3] - box[1]
        place(img, w, h).save(argv[2])
        print(f"{argv[2]}: ink {aw}x{ah} at {(w - aw) // 2},{(h - ah) // 2}")
    elif cmd == "scale":
        w, h = (int(v) for v in argv[3].lower().split("x"))
        scale(Image.open(argv[1]).convert("RGBA"), w, h).save(argv[2])
    elif cmd == "sheet":
        sheet(argv[2:], argv[1])
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
