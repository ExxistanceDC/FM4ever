#!/usr/bin/env python3
"""Composes the loading screen's controller picture per pad style, from the player's game files.

    python prompt_pictures.py <Media\\UI\\Textures.zip> <prompts folder> [--jobs N]
    python prompt_pictures.py --make-patch <original: Textures.zip or .png> <cleaned .png> <patch .png>

The game's 1280x582 loading picture (UI4\\DynamicLoading\\Bckgd_Mode_Controller) is a backdrop with the
Xbox 360 pad and its labels baked in. FM4ever ships, per style folder of <prompts folder> (xbox,
playstation, nintendo, nintendo_swap), the pad with its lines and labels on nothing
(loading_overlay.png, 2560x1164); this lays it over the game's own
backdrop, scaled to twice its size, and writes loading.png beside it (the renderer draws it in place of
the original: fm4\\src\\gpu\\wide_art.cpp). The game's picture never ships: setup runs this at install
with the player's files.

The old pad, its lines and labels come out of the backdrop by a difference patch,
<prompts folder>\\loading_backdrop_patch.png: the player cleaned the backdrop by hand, and
what ships is only the per-pixel difference, which is useless without the player's own picture (a
mod patch; no pixel of the game's ships). The patch is a 1280x582 PNG, 16 bits per sample, RGBA: R, G,
B = cleaned - original + 32768 (the differences span -255..+20, too wide for 8 bits with an offset),
A = 65535 where the pixel changes, 0 where it is left as it is (there R, G, B = 32768). Its text chunks
hold the SHA-256 of the original's RGBA (the patch is applied only to that exact picture) and of the
result's. --make-patch writes it from the two pictures and checks that original + patch gives the
cleaned picture exactly.

When the patch is missing or the player's backdrop is not the one it was made from, the old pad's area
is filled from around it instead (each row of the box blended between the colours just left and right
of it; it leaves faint streaks), and the output says so.

The styles are made side by side (--jobs N, default one per style up to the core count; 1: one after another, the
same files). Each loading.png is written under a temporary name and renamed over the old one.

Stdlib only (setup's embedded Python). Exit 0 when every style was written, 1 when one failed.
"""
import array
import hashlib
import os
import struct
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fzip import FZip  # noqa: E402
from xds import Xds, read_png, write_png  # noqa: E402

MEMBER = "ui4/dynamicloading/bckgd_mode_controller"
STYLES = ("xbox", "playstation", "nintendo", "nintendo_swap")
W, H = 1280, 582
# The old pad's area in the 1280x582 picture: its 512 frame sits at 380, 43; the pad and its labels and
# lines span x 300-1000, y 140-470 of the picture (measured on the redrawn pads' backdrop: the labels
# reach x 316 (STEERING) and 1000 (HAND BRAKE), y 143 (CHANGE VIEW) to 455 (the grips)).
CLEAR = (300, 136, 1004, 476)
PATCH = "loading_backdrop_patch.png"
ZERO = 32768                                     # a patch sample of no change
KEY_SOURCE, KEY_RESULT = b"FM4ever-Source-SHA256", b"FM4ever-Result-SHA256"
PNG_SIG = b"\x89PNG\r\n\x1a\n"


def backdrop(textures):
    z = FZip(textures)
    try:
        for info in z.infos():
            name = info.filename.replace("\\", "/").lower()
            if name.rsplit(".", 1)[0].endswith(MEMBER):
                x = Xds(z.read(info), info.filename)
                w, h, rgba = x.decode_rgba()
                if (w, h) != (W, H):
                    raise ValueError(f"{info.filename} is {w}x{h}, not {W}x{H}")
                return bytearray(rgba)
    finally:
        z.close()
    raise FileNotFoundError(f"no {MEMBER} in {textures}")


def clear_old_pad(rgba):
    """Fills CLEAR row by row with a blend between the pixels just outside it (the backdrop behind)."""
    x0, y0, x1, y1 = CLEAR
    n = x1 - x0
    for y in range(y0, y1):
        o = y * W * 4
        left = rgba[o + (x0 - 1) * 4:o + x0 * 4]
        right = rgba[o + x1 * 4:o + (x1 + 1) * 4]
        row = bytearray(n * 4)
        for i in range(n):
            t = (i + 0.5) / n
            row[i * 4:i * 4 + 4] = bytes(int(left[c] + (right[c] - left[c]) * t + 0.5) for c in range(4))
        rgba[o + x0 * 4:o + x1 * 4] = row
    # Soften the box's top and bottom edges into the rows above and below it.
    for y in range(y0, y1):
        f = min(y - y0, y1 - 1 - y)
        if f >= 12:
            continue
        o = y * W * 4
        ref = (y0 - 1) if y - y0 < y1 - 1 - y else y1
        r = ref * W * 4
        t = f / 12.0
        for i in range(x0 * 4, x1 * 4):
            rgba[o + i] = int(rgba[r + i] + (rgba[o + i] - rgba[r + i]) * t + 0.5)
    return rgba


# ------------------------------------------------------------------------------------ the backdrop patch
def _chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def write_png16(path, width, height, samples, text):
    """16-bit RGBA PNG of `samples` (an array('H'), width * height * 4), rows unfiltered, with tEXt chunks."""
    be = array.array("H", samples)
    if sys.byteorder == "little":
        be.byteswap()
    raw = be.tobytes()
    stride = width * 8
    rows = b"".join(b"\x00" + raw[y * stride:(y + 1) * stride] for y in range(height))
    data = PNG_SIG + _chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 16, 6, 0, 0, 0))
    for key, value in text.items():
        data += _chunk(b"tEXt", key + b"\0" + value.encode("latin-1"))
    data += _chunk(b"IDAT", zlib.compress(rows, 9)) + _chunk(b"IEND", b"")
    Path(path).write_bytes(data)


def read_png16(path):
    """(width, height, array('H') of RGBA samples, {tEXt key: value}) of a 16-bit RGBA PNG."""
    data = Path(path).read_bytes()
    if data[:8] != PNG_SIG:
        raise ValueError(f"{path}: not a PNG")
    pos, idat, text, head = 8, bytearray(), {}, None
    while pos < len(data):
        n, tag = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if tag == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif tag == b"tEXt":
            key, _, value = body.partition(b"\0")
            text[key] = value.decode("latin-1")
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
    if head is None or head[2:] != (16, 6, 0, 0, 0):
        raise ValueError(f"{path}: not a 16-bit RGBA, non-interlaced PNG")
    width, height = head[0], head[1]
    stride, bpp = width * 8, 8
    raw = zlib.decompress(bytes(idat))
    out = bytearray()
    prev = bytearray(stride)
    for y in range(height):
        ft = raw[y * (stride + 1)]
        cur = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if ft == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif ft == 2:
            cur = bytearray((a + b) & 0xFF for a, b in zip(cur, prev))
        elif ft == 3:
            for i in range(stride):
                cur[i] = (cur[i] + (((cur[i - bpp] if i >= bpp else 0) + prev[i]) >> 1)) & 0xFF
        elif ft == 4:
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                c = prev[i - bpp] if i >= bpp else 0
                p = a + prev[i] - c
                pa, pb, pc = abs(p - a), abs(p - prev[i]), abs(p - c)
                cur[i] = (cur[i] + (a if pa <= pb and pa <= pc else prev[i] if pb <= pc else c)) & 0xFF
        elif ft != 0:
            raise ValueError(f"{path}: bad filter {ft} in row {y}")
        out += cur
        prev = cur
    samples = array.array("H")
    samples.frombytes(bytes(out))
    if sys.byteorder == "little":
        samples.byteswap()
    return width, height, samples, text


def sha256(rgba):
    return hashlib.sha256(bytes(rgba)).hexdigest()


def make_patch(original, cleaned):
    """The patch samples (see the module's notes) taking `original` to `cleaned` (both W x H RGBA)."""
    samples = array.array("H", [ZERO, ZERO, ZERO, 0]) * (W * H)
    for i in range(0, W * H * 4, 4):
        if original[i:i + 4] == cleaned[i:i + 4]:
            continue
        if original[i + 3] != cleaned[i + 3]:
            raise ValueError(f"alpha differs at pixel {i // 4 % W}, {i // 4 // W}: the backdrop is opaque")
        for c in range(3):
            samples[i + c] = ZERO + cleaned[i + c] - original[i + c]
        samples[i + 3] = 0xFFFF
    return samples


def apply_patch(rgba, samples):
    """`rgba` + the patch, in place, only where the patch's mask is set."""
    stride = W * 4
    for y in range(H):
        o = y * stride
        mask = samples[o + 3:o + stride:4]
        if not any(mask):
            continue
        for x in range(W):
            if not mask[x]:
                continue
            i = o + x * 4
            for c in range(3):
                v = rgba[i + c] + samples[i + c] - ZERO
                if not 0 <= v <= 255:
                    raise ValueError(f"patch out of range at pixel {x}, {y}")
                rgba[i + c] = v
    return rgba


def clean_backdrop(rgba, patch):
    """The backdrop without the old pad: patched when the patch fits this backdrop, else box-filled.
    Returns (rgba, what was done)."""
    if not patch.is_file():
        return clear_old_pad(rgba), f"no {patch}: the old pad's area filled from around it"
    try:
        w, h, samples, text = read_png16(patch)
        if (w, h) != (W, H):
            raise ValueError(f"{patch} is {w}x{h}, not {W}x{H}")
        have = sha256(rgba)
        if text.get(KEY_SOURCE) != have:
            return (clear_old_pad(rgba), f"this backdrop (SHA-256 {have}) is not the one {patch.name} was made "
                    f"from ({text.get(KEY_SOURCE)}): the old pad's area filled from around it")
        out = apply_patch(bytearray(rgba), samples)
        if sha256(out) != text.get(KEY_RESULT):
            raise ValueError("the patched backdrop's SHA-256 does not match the patch's")
        return out, f"backdrop cleaned with {patch.name}"
    except (ValueError, OSError, zlib.error, struct.error) as e:
        return clear_old_pad(rgba), f"{e}: the old pad's area filled from around it"


def make_patch_file(original, cleaned, out):
    """--make-patch: writes the patch, then checks that original + patch == cleaned, pixel for pixel."""
    if original.suffix.lower() == ".zip":
        orig = bytes(backdrop(original))
    else:
        w, h, orig, _ = read_png(original)
        if (w, h) != (W, H):
            raise ValueError(f"{original} is {w}x{h}, not {W}x{H}")
    w, h, clean, _ = read_png(cleaned)
    if (w, h) != (W, H):
        raise ValueError(f"{cleaned} is {w}x{h}, not {W}x{H}")
    samples = make_patch(orig, clean)
    write_png16(out, W, H, samples, {KEY_SOURCE: sha256(orig), KEY_RESULT: sha256(clean)})
    w, h, back, text = read_png16(out)
    rebuilt = apply_patch(bytearray(orig), back)
    ok = (w, h) == (W, H) and back == samples and bytes(rebuilt) == bytes(clean) and \
        text[KEY_RESULT] == sha256(rebuilt)
    changed = sum(1 for i in range(3, W * H * 4, 4) if samples[i])
    print(f"prompt_pictures: {out} ({out.stat().st_size} bytes, {changed} pixels changed); "
          f"original + patch == cleaned: {'yes' if ok else 'NO'}")
    return 0 if ok else 1


def double(rgba):
    """2x bilinear (each new texel between its source neighbours)."""
    w2 = W * 2
    rows = []
    for y in range(H):
        src = rgba[y * W * 4:(y + 1) * W * 4]
        nxt = src[4:] + src[-4:]
        mid = bytes((a + b + 1) >> 1 for a, b in zip(src, nxt))
        row = bytearray(w2 * 4)
        for c in range(4):
            row[c::8] = src[c::4]
            row[4 + c::8] = mid[c::4]
        rows.append(row)
    out = bytearray(w2 * H * 2 * 4)
    for y in range(H):
        a = rows[y]
        b = rows[y + 1] if y + 1 < H else a
        out[(2 * y) * w2 * 4:(2 * y + 1) * w2 * 4] = a
        out[(2 * y + 1) * w2 * 4:(2 * y + 2) * w2 * 4] = bytes((p + q + 1) >> 1 for p, q in zip(a, b))
    return out


def over(base, top, width, height):
    """`top` (straight alpha) over the opaque `base`, both width x height RGBA; rows with no cover skipped."""
    out = bytearray(base)
    stride = width * 4
    for y in range(height):
        o = y * stride
        alpha = top[o + 3:o + stride:4]
        if not any(alpha):
            continue
        for x in range(width):
            a = alpha[x]
            if not a:
                continue
            i = o + x * 4
            if a == 255:
                out[i:i + 3] = top[i:i + 3]
            else:
                for c in range(3):
                    out[i + c] = (top[i + c] * a + out[i + c] * (255 - a) + 127) // 255
    return out


_BASE = None  # the doubled, cleaned backdrop, in each worker process


def _set_base(base):
    global _BASE
    _BASE = base


def compose_style(prompts, style):
    """One style's loading.png from its overlay over _BASE. Written to a temporary name and renamed over the old one,
    so the game, which may be starting meanwhile, reads the old picture or the new one, never half of one.
    Returns (ok, message)."""
    overlay = prompts / style / "loading_overlay.png"
    if not overlay.is_file():
        return False, f"prompt_pictures: no {overlay}"
    w, h, top, _ = read_png(overlay)
    if (w, h) != (W * 2, H * 2):
        return False, f"prompt_pictures: {overlay} is {w}x{h}, not {W * 2}x{H * 2}"
    out = prompts / style / "loading.png"
    tmp = out.with_name(out.name + ".new")
    try:
        write_png(tmp, w, h, over(_BASE, top, w, h))
        os.replace(tmp, out)
    except OSError as e:
        # (Windows: the game had the picture open; the next start of setup makes it again)
        tmp.unlink(missing_ok=True)
        return False, f"prompt_pictures: {out} not replaced: {e}"
    return True, f"prompt_pictures: {out}"


def _compose(args):
    return compose_style(*args)


def main():
    if len(sys.argv) == 5 and sys.argv[1] == "--make-patch":
        return make_patch_file(Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]))
    args = sys.argv[1:]
    jobs = 0
    if len(args) >= 2 and args[-2] == "--jobs":
        jobs, args = int(args[-1]), args[:-2]
    if len(args) != 2:
        print(__doc__)
        return 2
    textures, prompts = Path(args[0]), Path(args[1])
    cleaned, note = clean_backdrop(backdrop(textures), prompts / PATCH)
    print(f"prompt_pictures: {note}")
    base = double(cleaned)
    # The styles side by side (each about 5 s of PNG work in Python), in style order in the output either way.
    jobs = max(1, min(len(STYLES), jobs or os.cpu_count() or 1))
    work = [(prompts, style) for style in STYLES]
    if jobs == 1:
        _set_base(base)
        results = [_compose(a) for a in work]
    else:
        with ProcessPoolExecutor(max_workers=jobs, initializer=_set_base, initargs=(base,)) as pool:
            results = list(pool.map(_compose, work))
    for _, message in results:
        print(message)
    return 0 if all(ok for ok, _ in results) else 1


if __name__ == "__main__":
    sys.exit(main())
