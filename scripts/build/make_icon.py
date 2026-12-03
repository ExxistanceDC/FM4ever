"""FM4ever's app icon: FM4ever.ico from the player's art, and a preview sheet.

    python scripts\\build\\make_icon.py build   ART_DIR OUT.ico
    python scripts\\build\\make_icon.py preview ART_DIR OUT_DIR
    python scripts\\build\\make_icon.py setup   ART_DIR OUT.ico [--preview SHEET.png] [--png OUT.png]

ART_DIR (data\\art\\icon\\, not in git) holds FM4ever_256.png: one square PNG, 256x256 or larger,
with a transparent background. Hand-made small sizes may sit next to it as FM4ever_<N>.png
(N one of the icon's sizes below, the image N x N); each replaces the downscaled image at its size.

build    writes the .ico: 16, 20, 24, 32, 40, 48, 64, 96 and 256 px, all 32-bit with alpha; 16-96
         as uncompressed bitmaps (with the 1-bit mask set where alpha is 0), 256 PNG-compressed.
         fm4\\CMakeLists.txt runs this when the art is there, so new art only needs a rebuild.
preview  writes OUT_DIR\\icon-preview.png: every size at 1:1 and zoomed 4x (nearest neighbour) on a
         light and a dark background, and for 16 / 24 / 32 an alternative made from the art's
         largest shape alone (the "4" of the player's logo, without "EVER"), side by side. The
         alternative's images go to OUT_DIR\\four-only\\FM4ever_<N>.png: copied into ART_DIR they
         become hand-made sizes (the build then uses them).
setup    writes FM4ever-Setup.exe's .ico: the same sizes, the art's shape in black on an opaque white
         square (no hand-made sizes), so setup is told apart from the game.

Downscaling is Lanczos on premultiplied alpha in floating point: the colour of transparent pixels
(black in the player's art) cannot bleed into the edges as a dark fringe, and Lanczos' overshoot
is clamped (alpha to 0..1, colour to 0..alpha) so it cannot leave a bright one either.
Needs Pillow and numpy, both in the project venv (Tools\\py).
"""
import argparse
import io
import os
import re
import struct
import sys
from collections import deque
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 256)
BASE_NAME = 'FM4ever_256.png'
HAND_RE = re.compile(r'^FM4ever_(\d+)\.png$', re.IGNORECASE)
ALT_SIZES = (16, 24, 32)  # where Windows shows the icon smallest: title bar, taskbar, Alt+Tab


def fail(message):
    sys.exit(f'make_icon: {message}')


def rgba(im):
    """A plain RGBA copy (no PNG chunks such as gAMA carried along)."""
    return Image.fromarray(np.asarray(im.convert('RGBA'), dtype=np.uint8).copy())


def load_base(art_dir):
    path = art_dir / BASE_NAME
    if not path.is_file():
        fail(f'{path} not found')
    with Image.open(path) as im:
        base = rgba(im)
    if base.width != base.height or base.width < 256:
        fail(f'{path} is {base.width}x{base.height}; it must be square, 256x256 or larger')
    return base


def downscale(im, size):
    """Lanczos resize on premultiplied alpha, in float; returns straight-alpha RGBA."""
    if im.size == (size, size):
        return rgba(im)
    a = np.asarray(im, dtype=np.float32) / 255.0
    alpha = a[..., 3]
    planes = [a[..., c] * alpha for c in range(3)] + [alpha]
    out = [np.asarray(Image.fromarray(np.ascontiguousarray(p)).resize(
        (size, size), Image.Resampling.LANCZOS), dtype=np.float32) for p in planes]
    al = np.clip(out[3], 0.0, 1.0)
    rgb = np.stack([np.clip(p, 0.0, al) for p in out[:3]], axis=-1)
    rgb /= np.where(al > 0.0, al, 1.0)[..., None]
    q = np.round(np.concatenate([rgb, al[..., None]], axis=-1) * 255.0).astype(np.uint8)
    q[q[..., 3] == 0] = 0
    return Image.fromarray(q)


def icon_images(art_dir):
    """{size: (image, where it came from)} for every icon size."""
    base = load_base(art_dir)
    hand = {}
    for path in art_dir.iterdir():
        m = HAND_RE.match(path.name)
        if not m or path.name.lower() == BASE_NAME.lower():
            continue
        size = int(m.group(1))
        if size not in SIZES:
            print(f'make_icon: ignoring {path.name}: {size} is not one of the icon sizes {SIZES}')
            continue
        with Image.open(path) as im:
            img = rgba(im)
        if img.size != (size, size):
            fail(f'{path} is {img.width}x{img.height}, expected {size}x{size}')
        hand[size] = img
    images = {}
    for size in SIZES:
        if size in hand:
            images[size] = (hand[size], 'hand-made')
        else:
            images[size] = (downscale(base, size), 'the art' if base.width == size else 'downscaled')
    return images


def dib_entry(im):
    """A 32-bit BGRA icon bitmap: BITMAPINFOHEADER (height doubled), bottom-up rows, AND mask."""
    w, h = im.size
    px = np.asarray(im, dtype=np.uint8)
    bgra = np.ascontiguousarray(px[::-1, :, [2, 1, 0, 3]])
    stride = ((w + 31) // 32) * 4
    mask = np.zeros((h, stride), np.uint8)
    bits = np.packbits(px[::-1, :, 3] == 0, axis=1)
    mask[:, :bits.shape[1]] = bits
    header = struct.pack('<IiiHHIIiiII', 40, w, h * 2, 1, 32, 0, bgra.size + mask.size, 0, 0, 0, 0)
    return header + bgra.tobytes() + mask.tobytes()


def png_entry(im):
    buf = io.BytesIO()
    im.save(buf, 'PNG', optimize=True)
    return buf.getvalue()


def write_ico(path, images):
    """images: [(size, RGBA image)], smallest first; 256 and up PNG-compressed."""
    blobs = [(size, png_entry(im) if size >= 256 else dib_entry(im)) for size, im in images]
    out = bytearray(struct.pack('<HHH', 0, 1, len(blobs)))
    offset = 6 + 16 * len(blobs)
    for size, data in blobs:
        out += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    for _, data in blobs:
        out += data
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + '.tmp')
    tmp.write_bytes(out)
    os.replace(tmp, path)
    return len(out)


def check_ico(path, images):
    """Reads the .ico back with Pillow and compares every entry with what was written."""
    with Image.open(path) as ico:
        got = sorted(ico.info['sizes'])
        if got != sorted((s, s) for s in images):
            fail(f'{path}: holds {got}, expected {sorted(images)}')
        for size, im in images.items():
            ico.size = (size, size)
            ico.load()
            if not np.array_equal(np.asarray(ico.convert('RGBA')), np.asarray(im)):
                fail(f'{path}: the {size} px entry does not read back as written')


SETUP_FILL = 0.70  # the "4"'s longer side, of the icon's


def setup_images(art_dir):
    """FM4ever Setup's icon at every size: the art's shape in black on an opaque white square, so it is told apart
    from the game's red one. Each size drawn from the art itself, not from a larger icon."""
    base = load_base(art_dir)
    alpha = Image.fromarray(np.asarray(base, dtype=np.uint8)[..., 3])
    shape = alpha.crop(alpha.getbbox())
    shape = Image.fromarray(np.asarray(shape, dtype=np.float32) / 255.0)
    images = {}
    for size in SIZES:
        k = SETUP_FILL * size / max(shape.size)
        w, h = max(1, round(shape.width * k)), max(1, round(shape.height * k))
        ink = np.clip(np.asarray(shape.resize((w, h), Image.Resampling.LANCZOS), dtype=np.float32), 0.0, 1.0)
        cover = np.zeros((size, size), np.float32)
        y, x = (size - h) // 2, (size - w) // 2
        cover[y:y + h, x:x + w] = ink
        grey = np.round((1.0 - cover) * 255.0).astype(np.uint8)
        px = np.stack([grey, grey, grey, np.full_like(grey, 255)], axis=-1)
        images[size] = Image.fromarray(px)
    return images


def cmd_setup(args):
    art_dir, out = Path(args.art_dir), Path(args.out)
    images = setup_images(art_dir)
    size = write_ico(out, [(s, images[s]) for s in SIZES])
    check_ico(out, images)
    if args.preview:
        f = font(14)
        rows = [(f'{s} px', [tile(images[s], LIGHT), tile(images[s], DARK)] +
                 ([tile(images[s], LIGHT, 4)] if s <= 48 else [None])) for s in SIZES]
        render_table('FM4ever Setup\'s icon', 'Black on white, from the game\'s art.', ['1:1 light', '1:1 dark', '4x'],
                     rows, font(20), f).save(args.preview)
    print(f'make_icon: {out} ({size} bytes): {", ".join(map(str, SIZES))} px, black on white')
    if args.png:
        # The same 256 px image as a PNG: setup's Linux menu entry (Build-LinuxSetup.ps1, art/linux/fm4ever-setup.png)
        images[256].save(args.png, optimize=True)
        print(f'make_icon: {args.png}: 256 px, black on white')


def cmd_build(args):
    art_dir, out = Path(args.art_dir), Path(args.out)
    images = icon_images(art_dir)
    size = write_ico(out, [(s, images[s][0]) for s in SIZES])
    check_ico(out, {s: images[s][0] for s in SIZES})
    hand = [s for s in SIZES if images[s][1] == 'hand-made']
    print(f'make_icon: {out} ({size} bytes): {", ".join(map(str, SIZES))} px'
          + (f'; hand-made: {", ".join(map(str, hand))}' if hand else ''))


# --- preview ---------------------------------------------------------------------------------

LIGHT = (243, 243, 243)   # Windows 11 light title bar / taskbar
DARK = (32, 32, 32)       # Windows 11 dark title bar / taskbar
SHEET_BG = (255, 255, 255)
INK = (24, 24, 24)
DIM = (110, 110, 110)
PAD = 10


def largest_shape(base):
    """The art cut down to its largest connected shape (alpha > 0), cropped to a square."""
    a = np.asarray(base, dtype=np.uint8)
    solid = a[..., 3] > 0
    h, w = solid.shape
    label = np.zeros((h, w), np.int32)
    best, best_n = 0, 0
    n = 0
    for y0, x0 in zip(*np.nonzero(solid)):
        if label[y0, x0]:
            continue
        n += 1
        label[y0, x0] = n
        queue, count = deque([(y0, x0)]), 0
        while queue:
            y, x = queue.popleft()
            count += 1
            for ny, nx in ((y + 1, x), (y - 1, x), (y, x + 1), (y, x - 1)):
                if 0 <= ny < h and 0 <= nx < w and solid[ny, nx] and not label[ny, nx]:
                    label[ny, nx] = n
                    queue.append((ny, nx))
        if count > best_n:
            best, best_n = n, count
    keep = label == best
    cut = a.copy()
    cut[~keep] = 0
    ys, xs = np.nonzero(keep)
    x0, x1, y0, y1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    side = max(x1 - x0, y1 - y0)
    square = np.zeros((side, side, 4), np.uint8)
    oy, ox = (side - (y1 - y0)) // 2, (side - (x1 - x0)) // 2
    square[oy:oy + y1 - y0, ox:ox + x1 - x0] = cut[y0:y1, x0:x1]
    return Image.fromarray(square)


def tile(icon, bg, zoom=1):
    t = Image.new('RGBA', icon.size, bg + (255,))
    t.alpha_composite(icon)
    if zoom != 1:
        t = t.resize((icon.width * zoom, icon.height * zoom), Image.Resampling.NEAREST)
    return t.convert('RGB')


def font(size):
    try:
        return ImageFont.load_default(size=size)
    except TypeError:  # Pillow without FreeType
        return ImageFont.load_default()


def text_size(draw, text, f):
    l, t, r, b = draw.textbbox((0, 0), text, font=f)
    return r - l, b - t


def mock_bar(icon, bg, height, text, f):
    """A title bar / taskbar strip with the icon at 1:1 (and a title for the title bar)."""
    fg = INK if bg == LIGHT else (235, 235, 235)
    width = 260 if text else 64
    bar = Image.new('RGB', (width, height), bg)
    y = (height - icon.height) // 2
    x = 12 if text else (width - icon.width) // 2
    bar.paste(tile(icon, bg), (x, y))
    if text:
        d = ImageDraw.Draw(bar)
        tw, th = text_size(d, text, f)
        d.text((x + icon.width + 10, (height - th) // 2 - 1), text, fill=fg, font=f)
    return bar


def render_table(title, note, header, rows, f_title, f_text):
    """rows: [(label, [cell image or None, ...])]; header: column titles."""
    probe = ImageDraw.Draw(Image.new('RGB', (1, 1)))
    ncol = len(header)
    label_w = max(text_size(probe, r[0], f_text)[0] for r in rows) + 2 * PAD
    col_w = []
    for c in range(ncol):
        cells = [r[1][c] for r in rows if r[1][c] is not None]
        col_w.append(max([text_size(probe, header[c], f_text)[0]] + [im.width for im in cells]) + 2 * PAD)
    head_h = text_size(probe, 'Ag', f_title)[1] + text_size(probe, 'Ag', f_text)[1] * (1 + note.count('\n')) + 4 * PAD
    hdr_h = text_size(probe, 'Ag', f_text)[1] + 2 * PAD
    row_h = [max([text_size(probe, 'Ag', f_text)[1]] + [im.height for im in r[1] if im is not None]) + 2 * PAD
             for r in rows]
    width = label_w + sum(col_w) + 2 * PAD
    height = head_h + hdr_h + sum(row_h) + PAD
    sheet = Image.new('RGB', (width, height), SHEET_BG)
    d = ImageDraw.Draw(sheet)
    d.text((PAD, PAD), title, fill=INK, font=f_title)
    d.multiline_text((PAD, PAD * 2 + text_size(probe, 'Ag', f_title)[1]), note, fill=DIM, font=f_text)
    y = head_h
    x = PAD + label_w
    for c in range(ncol):
        d.text((x + PAD, y + PAD // 2), header[c], fill=DIM, font=f_text)
        x += col_w[c]
    y += hdr_h
    for (label, cells), rh in zip(rows, row_h):
        d.line((PAD, y - PAD // 2, width - PAD, y - PAD // 2), fill=(225, 225, 225))
        d.text((PAD * 2, y + PAD // 2), label, fill=INK, font=f_text)
        x = PAD + label_w
        for c in range(ncol):
            if cells[c] is not None:
                sheet.paste(cells[c], (x + PAD, y + PAD // 2))
            x += col_w[c]
        y += rh
    return sheet


def stack(parts):
    width = max(p.width for p in parts)
    sheet = Image.new('RGB', (width, sum(p.height for p in parts) + PAD * (len(parts) - 1)), SHEET_BG)
    y = 0
    for p in parts:
        sheet.paste(p, (0, y))
        y += p.height + PAD
    return sheet


def cmd_preview(args):
    art_dir, out_dir = Path(args.art_dir), Path(args.out_dir)
    images = icon_images(art_dir)
    base = load_base(art_dir)
    alt_base = largest_shape(base)
    alt = {s: downscale(alt_base, s) for s in ALT_SIZES}
    alt_dir = out_dir / 'four-only'
    alt_dir.mkdir(parents=True, exist_ok=True)
    for s, im in alt.items():
        im.save(alt_dir / f'FM4ever_{s}.png')

    f_title, f_text = font(20), font(14)
    where = {16: 'title bar', 24: 'taskbar (Windows 11)', 32: 'Alt+Tab', 48: 'desktop shortcut',
             96: 'Explorer large', 256: 'Explorer extra large'}

    # 1. The small sizes: today's icon (the whole art) against the "4" alone.
    rows = []
    for s in ALT_SIZES:
        cur = images[s][0]
        rows.append((f'{s} px  {where.get(s, "")}', [
            tile(cur, LIGHT), tile(cur, DARK), tile(cur, LIGHT, 4), tile(cur, DARK, 4),
            tile(alt[s], LIGHT), tile(alt[s], DARK), tile(alt[s], LIGHT, 4), tile(alt[s], DARK, 4)]))
    small = render_table(
        'Small sizes: the whole art (in FM4ever.ico now) | the "4" alone (alternative)',
        'Left four columns: what FM4ever.ico holds. Right four: the art\'s largest shape alone, '
        'cropped square.\nTo use the alternative: copy four-only\\FM4ever_16.png, _24 and _32 into '
        'data\\art\\icon\\ and rebuild.',
        ['1:1 light', '1:1 dark', '4x light', '4x dark',
         '"4" 1:1 light', '"4" 1:1 dark', '"4" 4x light', '"4" 4x dark'], rows, f_title, f_text)

    # 2. In context: a title bar (16) and a taskbar button (24), both themes, both versions.
    ctx_rows = []
    for name, src16, src24 in (('whole art', images[16][0], images[24][0]),
                               ('"4" alone', alt[16], alt[24])):
        ctx_rows.append((name, [
            mock_bar(src16, LIGHT, 32, 'FM4ever 0.1.0', f_text),
            mock_bar(src16, DARK, 32, 'FM4ever 0.1.0', f_text),
            mock_bar(src24, LIGHT, 48, '', f_text),
            mock_bar(src24, DARK, 48, '', f_text)]))
    context = render_table(
        'In context, 1:1', 'Title bar (16 px) and taskbar button (24 px), light and dark theme.',
        ['title bar, light', 'title bar, dark', 'taskbar, light', 'taskbar, dark'], ctx_rows,
        f_title, f_text)

    # 3. Every size in the .ico, 1:1 and 4x (256 is the art itself: 1:1 only).
    rows = []
    for s in SIZES:
        im, origin = images[s]
        zoom = s <= 96
        rows.append((f'{s} px  ({origin})', [
            tile(im, LIGHT), tile(im, DARK),
            tile(im, LIGHT, 4) if zoom else None, tile(im, DARK, 4) if zoom else None]))
    every = render_table(
        'Every size in FM4ever.ico', 'Lanczos on premultiplied alpha from the 256 art; 4x views are '
        'nearest neighbour (one square per pixel).',
        ['1:1 light', '1:1 dark', '4x light', '4x dark'], rows, f_title, f_text)

    sheet = stack([small, context, every])
    path = out_dir / 'icon-preview.png'
    sheet.save(path)
    print(f'make_icon: {path} ({sheet.width}x{sheet.height}); "4"-only sizes in {alt_dir}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build', help='write the .ico')
    b.add_argument('art_dir')
    b.add_argument('out')
    b.set_defaults(func=cmd_build)
    p = sub.add_parser('preview', help='write the preview sheet')
    p.add_argument('art_dir')
    p.add_argument('out_dir')
    p.set_defaults(func=cmd_preview)
    s = sub.add_parser('setup', help="write FM4ever Setup's .ico (black on white)")
    s.add_argument('art_dir')
    s.add_argument('out')
    s.add_argument('--preview', help='also write a preview sheet here (PNG)')
    s.add_argument('--png', help='also write the 256 px image here (PNG: the Linux menu entry)')
    s.set_defaults(func=cmd_setup)
    args = ap.parse_args()
    args.func(args)


if __name__ == '__main__':
    main()
