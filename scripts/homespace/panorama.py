#!/usr/bin/env python3
"""360-degree HDR panoramas of FM4's own scenery, for homespaces.

A capture (the game's bind_panorama key, F11, or a scripted run: fm4\\src\\game\\panorama.cpp) writes
six frames of the game's scene drawn from one point in six directions, with the cars left out
(<name>-0.fpk ... <name>-5.fpk: front, right, back, left, up, down) and <name>.json (the point, the
first view's yaw, each view's world-to-view matrix and field of view).  This tool takes the HDR scene
before the game's tone map from each frame (`fpk scene`) and resamples the six views into one
equirectangular picture.

    python panorama.py faces <capture.json> [--scale 3]
        fpk scene for each face: <name>-<f>.pfm / .json / -preview.bmp next to the capture
    python panorama.py stitch <capture.json> <out.hdr> [--width 4096] [--keep]
        the panorama (Radiance .hdr, linear scene units), <out>.json (where it was taken, the
        game's exposure and tone curve there) and <out>-preview.png (tone-mapped as the game
        did); runs `faces` first when the faces are missing, and deletes their .pfm afterwards
        unless --keep
    python panorama.py soften <pano.hdr> [<out.hdr>] [--strength 1] [--grain 6]
        the panorama a homespace uses: the sun's glare on the ground taken out (soften_glare; it
        would lie on the floor as a fixed white patch beside the car) and the floor's grain
        smoothed around the azimuth (smooth_floor; it would shimmer as moire around the car):
        <pano>-soft.hdr, .json, -preview.png
    python panorama.py view <pano.hdr> <out.png> [--yaw D] [--pitch D] [--fov D] [--aspect A]
                       [--width W]
        a perspective view out of the panorama (yaw relative to its front), tone-mapped as the
        game did where it was taken
    python panorama.py check <file.hdr> [--height 1.2] [--out DIR] [--truth ROOM [--front D]]
        is this equirectangular photo any good as a homespace: the
        nearest standing thing per azimuth (the ground-contact method), the ground's flatness, the
        floor's line pattern, the light, the nadir, the far boundary, resolution / tilt / range and
        the night risk, each green / amber / red, a verdict (the worst wins) and DIR\\check-<name>.png
        (--truth: the estimate against a room's hand-read ground line, e.g. schadowplatz)
    python panorama.py check <pano.hdr> <frame-N.fpk> <out.png> [--spot frame-N.spot.json]
        the F10 view check: the panorama seen with the camera of an F10 frame taken at the same
        spot, beside that frame's own scene (both through the game's exposure and curve there);
        prints how close they are
    python panorama.py import <src.hdr> <out.hdr> --height H [--front D] [--match HomeSpace07]
                       [--gain G] [--clip C] [--credit TEXT] [--url URL] [--licence L]
        an OUTSIDE panorama (a CC0 HDRI, a 360-degree photo: equirectangular Radiance .hdr, any
        2:1 size, its centre column ahead, turning right to the right) as a homespace panorama:
        turned so its direction D degrees right of the centre is the first view (the menus'
        default view behind the car), resampled to 4096 x 2048, scaled into the game's scene
        units (--match: the median luminance of one of FM4's own photographed rooms, times
        --gain), with a <out>.json as stitch writes one (the camera's height H above the ground,
        the room template's exposure and tone curve, the light's direction from the brightest
        part of the sky, the source and its licence) and <out>-preview.png; then `soften` it

The panorama's layout ("viewer" orientation): the first view (the F10's direction) at the centre
column, turning right to the right, the zenith at the top row.  Directions are the game's world:
y up, yaw = atan2(x, z) (turning right increases it), a camera's matrix rows as the game keeps
them (row vectors; columns right, up, forward).

numpy + Pillow (the venv in Tools\\py); fpk.exe from out\\fm4.  The panoramas are made from the
game's data: they stay in out\\ (git-ignored).
"""
import argparse
import json
import math
import os
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
FPK = ROOT / "out" / "fm4" / "fpk.exe"
FACE_NAMES = ("front", "right", "back", "left", "up", "down")


# -- files ------------------------------------------------------------------------------------------
def read_pfm(path):
    data = Path(path).read_bytes()
    parts, at = [], 0
    while len(parts) < 3:
        end = data.index(b"\n", at)
        line = data[at:end].strip()
        at = end + 1
        if line:
            parts.append(line)
    if parts[0] != b"PF":
        raise ValueError(f"{path}: not a colour PFM")
    w, h = map(int, parts[1].split())
    scale = float(parts[2])
    dtype = "<f4" if scale < 0 else ">f4"
    img = np.frombuffer(data, dtype=dtype, count=w * h * 3, offset=at).reshape(h, w, 3)
    return np.ascontiguousarray(img[::-1]).astype(np.float32)  # PFM rows run bottom to top


def write_hdr(path, img):
    """Radiance RGBE, flat scanlines."""
    h, w, _ = img.shape
    v = np.maximum(img.astype(np.float32), 0.0)
    m = v.max(axis=2)
    e = np.zeros(m.shape, np.int32)
    mant, e = np.frexp(m)
    scale = np.where(m > 1e-32, mant * 256.0 / np.maximum(m, 1e-32), 0.0)
    rgbe = np.zeros((h, w, 4), np.uint8)
    rgbe[..., :3] = np.clip(v * scale[..., None], 0, 255).astype(np.uint8)
    rgbe[..., 3] = np.where(m > 1e-32, np.clip(e + 128, 0, 255), 0).astype(np.uint8)
    with open(path, "wb") as f:
        f.write(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {h} +X {w}\n".encode("ascii"))
        f.write(rgbe.tobytes())


def read_hdr(path):
    data = Path(path).read_bytes()
    at = data.index(b"\n\n") + 2
    end = data.index(b"\n", at)
    dims = data[at:end].split()
    h, w = int(dims[1]), int(dims[3])
    at = end + 1
    raw = np.frombuffer(data, np.uint8, offset=at)
    if raw.size >= 4 and raw[0] == 2 and raw[1] == 2 and w >= 8:  # run-length scanlines
        out = np.zeros((h, w, 4), np.uint8)
        p = 0
        for y in range(h):
            p += 4
            for c in range(4):
                x = 0
                while x < w:
                    n = int(raw[p]); p += 1
                    if n > 128:
                        n -= 128
                        out[y, x:x + n, c] = raw[p]; p += 1
                    else:
                        out[y, x:x + n, c] = raw[p:p + n]; p += n
                    x += n
        rgbe = out
    else:
        rgbe = raw[:w * h * 4].reshape(h, w, 4)
    e = rgbe[..., 3].astype(np.int32)
    f = np.where(e > 0, np.ldexp(1.0, e - 136), 0.0).astype(np.float32)
    return rgbe[..., :3].astype(np.float32) * f[..., None]


# -- the game's tone map (fpk scene's .json: its exposure and Hable's curve) -----------------------
def tone_map(img, tm):
    """The scene through the game's exposure and filmic curve, as its frontbuffer holds it (the
    square root of the curve's 0-1 output; without the grading LUT and the saturation)."""
    h = tm["hable"]
    x = np.maximum(img, 0.0) * tm["exposure"]
    y = ((x * (h["A"] * x + h["CB"]) + h["DE"]) / (x * (h["A"] * x + h["B"]) + h["DF"]) - h["EF"]) / h["fW"]
    return (np.sqrt(np.clip(y, 0.0, 1.0)) * 255.0 + 0.5).astype(np.uint8)


# -- geometry ---------------------------------------------------------------------------------------
def axes(view):
    """right, up, forward of a world-to-view matrix as the game keeps it (16 floats, row vectors)."""
    m = np.asarray(view, np.float64).reshape(4, 4)
    return m[:3, 0], m[:3, 1], m[:3, 2]


def directions(yaw_deg, width, height, y0, y1):
    """World directions of the panorama's pixel centres, rows y0..y1."""
    xs = (np.arange(width) + 0.5) / width
    ys = (np.arange(y0, y1) + 0.5) / height
    az = math.radians(yaw_deg) + (xs - 0.5) * 2.0 * math.pi
    el = (0.5 - ys) * math.pi
    ce = np.cos(el)[:, None]
    d = np.empty((y1 - y0, width, 3), np.float64)
    d[..., 0] = ce * np.sin(az)[None, :]
    d[..., 1] = np.sin(el)[:, None]
    d[..., 2] = ce * np.cos(az)[None, :]
    return d


def bilinear(img, px, py):
    h, w, _ = img.shape
    px = np.clip(px, 0.0, w - 1.0)
    py = np.clip(py, 0.0, h - 1.0)
    x0 = np.minimum(px.astype(np.int64), w - 2)
    y0 = np.minimum(py.astype(np.int64), h - 2)
    fx = (px - x0)[..., None].astype(np.float32)
    fy = (py - y0)[..., None].astype(np.float32)
    a = img[y0, x0]
    b = img[y0, x0 + 1]
    c = img[y0 + 1, x0]
    d = img[y0 + 1, x0 + 1]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def sample_equirect(pano, d, yaw_deg):
    """The panorama (viewer layout) in world directions d."""
    h, w, _ = pano.shape
    az = np.arctan2(d[..., 0], d[..., 2]) - math.radians(yaw_deg)
    az = (az + math.pi) % (2.0 * math.pi) - math.pi
    el = np.arcsin(np.clip(d[..., 1], -1.0, 1.0))
    px = (az / (2.0 * math.pi) + 0.5) * w - 0.5
    py = (0.5 - el / math.pi) * h - 0.5
    # wrap horizontally: pad one column
    padded = np.concatenate([pano, pano[:, :1]], axis=1)
    px = np.mod(px, w)
    return bilinear(padded, px, py)


# -- commands ---------------------------------------------------------------------------------------
def capture_files(capture):
    cap = json.loads(Path(capture).read_text())
    folder = Path(capture).parent
    return cap, folder, [folder / f["fpk"] for f in cap["faces"]]


def cmd_faces(args):
    cap, folder, fpks = capture_files(args.capture)
    for f, fpk in enumerate(fpks):
        out = fpk.with_suffix("")
        r = subprocess.run([str(FPK), "scene", str(fpk), str(out), "--scale", str(args.scale)],
                           capture_output=True, text=True)
        print(f"face {f} ({FACE_NAMES[f]}): " + (r.stdout.strip().splitlines() or ["?"])[-1])
        if r.returncode:
            raise SystemExit(f"fpk scene failed for {fpk}:\n{r.stderr}")
    near = cap.get("car_distance_m", -1)
    if 0 <= near < 12:
        print(f"note: the player's car stood {near:.1f} m from the spot; its sun shadow may show")


def cmd_stitch(args):
    cap, folder, fpks = capture_files(args.capture)
    bases = [p.with_suffix("") for p in fpks]
    if not all(Path(str(b) + ".pfm").is_file() for b in bases):
        cmd_faces(argparse.Namespace(capture=args.capture, scale=args.scale))
    faces = []
    for f, b in enumerate(bases):
        img = read_pfm(str(b) + ".pfm")
        meta = json.loads(Path(str(b) + ".json").read_text())
        r, u, fw = axes(cap["faces"][f]["view"])
        faces.append((img, r, u, fw, meta))
    tan_half = math.tan(math.radians(cap["fov_deg"]) / 2.0)
    feather = 1.0 - 1.0 / tan_half  # the overlap beyond 90 degrees, in the face's NDC
    width = args.width
    height = width // 2
    ss = 2  # 2x2 samples a pixel
    out = np.zeros((height, width, 3), np.float32)
    step = 64
    for y0 in range(0, height, step):
        y1 = min(height, y0 + step)
        d = directions(cap["yaw_deg"], width * ss, height * ss, y0 * ss, y1 * ss)
        acc = np.zeros(d.shape[:2] + (3,), np.float32)
        wsum = np.zeros(d.shape[:2], np.float32)
        for img, r, u, fw, meta in faces:
            h, w, _ = img.shape
            zc = d @ fw
            ok = zc > 1e-6
            zs = np.where(ok, zc, 1.0) * tan_half
            nx = (d @ r) / zs
            ny = (d @ u) / zs
            edge = np.maximum(np.abs(nx), np.abs(ny))
            wgt = np.where(ok, np.clip((1.0 - edge) / max(feather, 1e-3), 0.0, 1.0), 0.0)
            wgt = wgt * wgt * (3.0 - 2.0 * wgt)  # smooth
            sel = wgt > 0
            if not sel.any():
                continue
            px = (nx[sel] + 1.0) * 0.5 * w - 0.5
            py = (1.0 - ny[sel]) * 0.5 * h - 0.5
            acc[sel] += bilinear(img, px, py) * wgt[sel][:, None].astype(np.float32)
            wsum[sel] += wgt[sel]
        rows = acc / np.maximum(wsum, 1e-6)[..., None]
        out[y0:y1] = rows.reshape(y1 - y0, ss, width, ss, 3).mean(axis=(1, 3))
    write_hdr(args.out, out)
    front = faces[0][4]
    info = {
        "capture": str(Path(args.capture).name), "track_id": cap.get("track_id"), "eye": cap["eye"],
        "yaw_deg": cap["yaw_deg"], "height": cap.get("height", 1.1), "width": width,
        "rows": height, "layout": "viewer",
        "exposure": front["exposure"], "exposure_stops": front["exposure_stops"],
        "hable": front["hable"], "spot": cap.get("spot_when_started"),
        "faces_exposure": [f[4]["exposure"] for f in faces],
    }
    Path(args.out).with_suffix(".json").write_text(json.dumps(info, indent=1))
    preview = Path(str(Path(args.out).with_suffix("")) + "-preview.png")
    small = out[::2, ::2] if width > 2048 else out
    Image.fromarray(tone_map(small, front)).save(preview)
    lum = 0.2126 * out[..., 0] + 0.7152 * out[..., 1] + 0.0722 * out[..., 2]
    print(f"{args.out}: {width}x{height}; luminance median {np.median(lum):.4f}, 99% "
          f"{np.percentile(lum, 99):.3f}, max {lum.max():.3f}; front exposure {front['exposure']:.3f}; "
          f"preview {preview}")
    if not args.keep:
        for b in bases:
            Path(str(b) + ".pfm").unlink(missing_ok=True)


def gauss_matrix(n, sigma, wrap):
    """A Gaussian blur as an n x n matrix (rows sum to 1); wrap: the ends meet (azimuth)."""
    i = np.arange(n)
    d = i[:, None] - i[None, :]
    if wrap:
        d = (d + n // 2) % n - n // 2
    k = np.exp(-0.5 * (d / sigma) ** 2)
    return k / k.sum(axis=1, keepdims=True)


def soften_glare(pano, strength=1.0):
    """The sun's glare on the ground taken out of a panorama.

    In the race the road shines towards the sun (its specular reflection, up to 10-25 times the
    asphalt's own brightness), and the panorama keeps that shine from where it was taken.  On a
    homespace's floor it then lies as a fixed white patch beside the car, seen from every menu
    camera.  This finds the shine as a broad lobe below the horizon (on 8x8-pixel blocks, blurred
    3 degrees): each row's ground reference is its 25th percentile, the lobe's direction the
    circular mean of what stands out above 1.5 times that between 15 and 65 degrees down; within
    60 degrees of it (fading out by 100) and from 2 degrees below the horizon (fully by 8) the
    picture is scaled down to 1.2 times the reference.  The scale is smooth, so the asphalt's
    grain, paint and tyre marks stay; darker things (shade, grass) are left alone."""
    h, w, _ = pano.shape
    s = 8
    lum = 0.2126 * pano[..., 0] + 0.7152 * pano[..., 1] + 0.0722 * pano[..., 2]
    y = lum[:h - h % s, :w - w % s].reshape(h // s, s, w // s, s).mean(axis=(1, 3)).astype(np.float64)
    hh, ww = y.shape
    el = (0.5 - (np.arange(hh) + 0.5) / hh) * 180.0
    az = ((np.arange(ww) + 0.5) / ww - 0.5) * 360.0
    deg = ww / 360.0
    m = gauss_matrix(hh, 3 * deg, False) @ y @ gauss_matrix(ww, 3 * deg, True).T
    ref = np.percentile(m, 25, axis=1)
    ref = np.convolve(np.pad(ref, 4, mode="edge"), np.ones(9) / 9, mode="valid")
    band = (el < -15) & (el > -65)
    stand_out = np.maximum(m[band] / ref[band, None] - 1.5, 0.0).sum(axis=0)
    if stand_out.sum() <= 0:
        return pano, {"lobe_az_deg": None, "max_cut": 1.0}
    a = np.radians(az)
    lobe = math.degrees(math.atan2((stand_out * np.sin(a)).sum(), (stand_out * np.cos(a)).sum()))
    daz = np.abs((az - lobe + 180.0) % 360.0 - 180.0)
    w_az = np.clip((100.0 - daz) / 40.0, 0.0, 1.0)
    w_el = np.clip((-2.0 - el) / 6.0, 0.0, 1.0)
    w_az, w_el = w_az * w_az * (3 - 2 * w_az), w_el * w_el * (3 - 2 * w_el)
    f = np.minimum(1.0, 1.2 * ref[:, None] / m) ** (strength * w_el[:, None] * w_az[None, :])
    # back to full size (bilinear; the azimuth wraps)
    fy = (np.arange(h) + 0.5) / s - 0.5
    fx = (np.arange(w) + 0.5) / s - 0.5
    y0 = np.clip(np.floor(fy).astype(np.int64), 0, hh - 1)
    y1 = np.clip(y0 + 1, 0, hh - 1)
    ty = np.where(fy < 0, 0.0, np.clip(fy - np.floor(fy), 0.0, 1.0))[:, None]
    x0 = np.floor(fx).astype(np.int64) % ww
    x1 = (x0 + 1) % ww
    tx = (fx - np.floor(fx))[None, :]
    top = f[y0][:, x0] * (1 - tx) + f[y0][:, x1] * tx
    bot = f[y1][:, x0] * (1 - tx) + f[y1][:, x1] * tx
    scale = (top * (1 - ty) + bot * ty).astype(np.float32)
    return pano * scale[..., None], {"lobe_az_deg": round(lobe, 1), "max_cut": round(float(1.0 / f.min()), 1),
                                     "strength": strength}


def smooth_floor(pano, height=1.1, floor_radius=6.5, grain_m=0.006):
    """The floor's asphalt grain smoothed so it does not shimmer (swirl) around the car.

    The dome's floor (a disc of `floor_radius` m) takes the panorama's rows below the horizon. Near
    the car those rows are dense around the azimuth - 4096 columns on a ring of a few metres, 0.5 mm
    a column at 0.3 m - and the dome texture has no mipmaps, so the menus' cameras, a few metres
    off and nearly level, sample them far apart: the grain turns into moire that swirls around the
    car as the camera moves. Turn 10's photographed floors
    are soft there. The floor rows are blurred to `grain_m` on the ground, the same in every
    direction: around the azimuth (it wraps) by grain_m / (a column's width there) and across the
    rows by grain_m / (a row's depth there), both fading in over 3 degrees below the floor's edge;
    the rows above the floor, which the dome's wall shows, stay as they are."""
    h, w, _ = pano.shape
    el = (0.5 - (np.arange(h) + 0.5) / h) * math.pi  # elevation of each row
    edge = -math.atan2(height, floor_radius)
    rows = np.nonzero(el < edge)[0]
    if not len(rows):
        return pano, {}
    r = height / np.tan(-el[rows])                     # the ground distance of each floor row
    ramp = np.clip((edge - el[rows]) / math.radians(3.0), 0.0, 1.0)  # fade in over 3 degrees
    sigma_x = grain_m / (2 * math.pi * r / w) * ramp   # columns
    sigma_y = grain_m / ((math.pi / h) * (r * r + height * height) / height) * ramp  # rows
    # around the azimuth: a Gaussian per row through the FFT
    f = np.fft.rfftfreq(w)
    transfer = np.exp(-2.0 * (math.pi ** 2) * (sigma_x[:, None] ** 2) * (f[None, :] ** 2))
    out = pano.copy()
    step = 128
    for i in range(0, len(rows), step):
        sel = rows[i:i + step]
        spec = np.fft.rfft(pano[sel].astype(np.float64), axis=1)
        out[sel] = np.fft.irfft(spec * transfer[i:i + step, :, None], n=w, axis=1).astype(np.float32)
    # across the rows: each floor row a Gaussian of its own sigma over its neighbours
    reach = int(math.ceil(3 * float(sigma_y.max()))) if len(rows) else 0
    if reach > 0:
        src = out.copy()
        acc = np.zeros((len(rows), w, 3), np.float64)
        wsum = np.zeros(len(rows), np.float64)
        s = np.maximum(sigma_y, 1e-3)
        for k in range(-reach, reach + 1):
            wk = np.exp(-0.5 * (k / s) ** 2)
            idx = np.clip(rows + k, 0, h - 1)
            acc += wk[:, None, None] * src[idx]
            wsum += wk
        out[rows] = (acc / wsum[:, None, None]).astype(np.float32)
    return np.maximum(out, 0.0), {
        "grain_m": grain_m, "rows": int(len(rows)),
        "sigma_at": {f"{rr:g} m": [round(float(grain_m / (2 * math.pi * rr / w)), 1),
                                   round(float(grain_m / ((math.pi / h) * (rr * rr + height * height) / height)), 1)]
                     for rr in (0.3, 1.0, 3.0, 6.5)}}


def cmd_soften(args):
    src = Path(args.pano)
    out = Path(args.out) if args.out else src.with_name(src.stem + "-soft.hdr")
    pano = read_hdr(src)
    info = json.loads(src.with_suffix(".json").read_text())
    soft, note = soften_glare(pano, args.strength)
    info.pop("floor_smoothed", None)
    if not args.no_floor_smoothing:
        soft, floor_note = smooth_floor(soft, float(info.get("height", 1.1)), grain_m=args.grain / 1000.0)
        info["floor_smoothed"] = floor_note
    write_hdr(out, soft)
    info["glare_softened"] = dict(note, source=src.name)
    out.with_suffix(".json").write_text(json.dumps(info, indent=1))
    preview = Path(str(out.with_suffix("")) + "-preview.png")
    Image.fromarray(tone_map(soft[::2, ::2] if soft.shape[1] > 2048 else soft, info)).save(preview)
    if note["lobe_az_deg"] is None:
        print(f"{out}: no glare on the ground found; written unchanged")
    else:
        print(f"{out}: the ground's glare at {note['lobe_az_deg']:+.0f} degrees from the front, cut by up "
              f"to x{note['max_cut']}; preview {preview}")


# -- outside panoramas (a CC0 HDRI, a 360-degree photo) -----------------------------------------------
def _homespace():
    sys.path.insert(0, str(ROOT / "scripts" / "data"))
    import homespace  # noqa: E402 (stdlib; reads the game's files from the player's extraction)
    return homespace


def room_tone(hs, folder=None):
    """The exposure (stops) and Hable curve of the TrackSettings.xml the builder starts every room
    from (Mountain Pass's), in the form fpk scene's .json gives them: an outside panorama has no
    capture, so its previews, its HOMESPACE SELECT picture and the room itself use these. `folder`:
    another track's (e.g. one of FM4's own rooms, HomeSpaceNN)."""
    import re
    text = (hs.MEDIA / "tracks" / (folder or hs.SETTINGS_TEMPLATE) / "TrackSettings.xml").read_text(encoding="latin-1")
    ft = dict(re.findall(r'(\w+)="([^"]*)"', re.search(r"<filmicTone\b[^>]*/>", text).group(0)))
    a, b, c = float(ft["shoulderStrength"]), float(ft["linearStrength"]), float(ft["linearAngle"])
    d, e, f, w = float(ft["toeStrength"]), float(ft["toeNumerator"]), float(ft["toeDenominator"]), float(ft["white"])
    hable = {"A": a, "B": b, "CB": c * b, "DF": d * f, "DE": d * e, "EF": e / f, "W": w}
    hable["fW"] = (w * (a * w + c * b) + d * e) / (w * (a * w + b) + d * f) - e / f
    return float(ft["exposure"]), hable


def fm4_panorama(hs, folder):
    """One of FM4's own homespace panoramas (HomeSpaceNN), decoded to linear RGB."""
    import xds
    _, fw, w, h, gpu = hs.caff_texture(hs.panorama_bytes(folder))
    lin = np.frombuffer(bytes(xds.untile(xds.endian_swap(gpu, (fw >> 6) & 3), w, h, w, 4)), np.uint8)
    c = lin.reshape(h, w, 4).astype(np.float64)
    u, v = c[..., 0] / 255.0, np.maximum(c[..., 1] / 255.0, 1e-4)
    y = 2.0 ** ((c[..., 2] + c[..., 3] / 255.0 - 127.0) / 2.0)
    s = y / v
    return np.maximum(np.stack([u * s, y, s], axis=-1) @ np.array(hs.M_INV), 0.0).astype(np.float32)


def luminance(img):
    return 0.2126 * img[..., 0] + 0.7152 * img[..., 1] + 0.0722 * img[..., 2]


def sky_light(pano):
    """The direction the light comes from: the luminance- and solid-angle-weighted mean direction of
    the brightest 2 % of the sky (above 3 degrees). With the sun in the picture that is the sun;
    under an overcast sky, the brightest part of the clouds. (azimuth right of the first view,
    elevation), degrees."""
    h, w, _ = pano.shape
    el = (0.5 - (np.arange(h) + 0.5) / h) * math.pi
    az = ((np.arange(w) + 0.5) / w - 0.5) * 2.0 * math.pi
    rows = el > math.radians(3.0)
    lum = luminance(pano[rows]).astype(np.float64)
    sel = lum >= np.percentile(lum, 98)
    wgt = np.where(sel, lum, 0.0) * np.cos(el[rows])[:, None]
    ce = np.cos(el[rows])[:, None]
    x = (wgt * ce * np.sin(az)[None, :]).sum()
    z = (wgt * ce * np.cos(az)[None, :]).sum()
    y = (wgt * np.sin(el[rows])[:, None]).sum()
    return round(math.degrees(math.atan2(x, z)), 1), round(math.degrees(math.atan2(y, math.hypot(x, z))), 1)


def cmd_import(args):
    src = read_hdr(args.src)
    sh, sw, _ = src.shape
    width, height = args.width, args.width // 2
    # resample to width x height (bilinear; the azimuth wraps), turning the source's direction
    # --front (degrees right of its centre column) to the first view at the centre
    xs = ((np.arange(width) + 0.5) / width + args.front / 360.0) * sw - 0.5
    ys = (np.arange(height) + 0.5) / height * sh - 0.5
    padded = np.concatenate([src, src[:, :1]], axis=1)
    pano = np.empty((height, width, 3), np.float32)
    for y0 in range(0, height, 256):
        yy = np.repeat(ys[y0:y0 + 256, None], width, axis=1)
        xx = np.repeat(np.mod(xs, sw)[None, :], len(yy), axis=0)
        pano[y0:y0 + 256] = bilinear(padded, xx, yy)
    hs = _homespace()
    gain = args.gain
    note = f"x{args.gain:g}"
    if args.match:
        ref = float(np.median(luminance(fm4_panorama(hs, args.match))))
        own = float(np.median(luminance(pano)))
        gain *= ref / own
        note = f"median {own:.4f} -> {args.match}'s {ref:.4f}" + (f", then x{args.gain:g}" if args.gain != 1 else "")
    pano *= gain
    if args.clip:
        pano = np.minimum(pano, args.clip)
    stops, hable = room_tone(hs)
    sun_az, sun_el = sky_light(pano)
    write_hdr(args.out, pano)
    info = {
        "source": {"kind": "outside panorama", "file": Path(args.src).name, "credit": args.credit,
                   "url": args.url, "licence": args.licence},
        "yaw_deg": 0.0, "height": args.height, "width": width, "rows": height, "layout": "viewer",
        "front_deg": args.front, "gain": round(gain, 6), "clip": args.clip,
        "exposure": round(2.0 ** stops, 6), "exposure_stops": stops, "hable": hable,
        "sun": {"az_deg": sun_az, "el_deg": sun_el},
    }
    Path(args.out).with_suffix(".json").write_text(json.dumps(info, indent=1))
    preview = Path(str(Path(args.out).with_suffix("")) + "-preview.png")
    Image.fromarray(tone_map(pano[::2, ::2] if width > 2048 else pano, info)).save(preview)
    lum = luminance(pano)
    print(f"{args.out}: {sw}x{sh} -> {width}x{height}, its {args.front:+.1f} degrees ahead; scaled {gain:.5f} "
          f"({note}); luminance median {np.median(lum):.4f}, 99% {np.percentile(lum, 99):.3f}, max "
          f"{lum.max():.2f}; the light from {sun_az:+.0f} degrees, {sun_el:.0f} up; camera {args.height} m "
          f"above the ground; preview {preview}")


def camera_basis(yaw_deg, pitch_deg):
    y, p = math.radians(yaw_deg), math.radians(pitch_deg)
    fw = np.array([math.sin(y) * math.cos(p), math.sin(p), math.cos(y) * math.cos(p)])
    r = np.array([math.cos(y), 0.0, -math.sin(y)])
    u = np.cross(fw, r)  # LH: up = forward x right
    return r, u / np.linalg.norm(u), fw


def render_view(pano, pano_yaw, r, u, fw, fov_v_deg, aspect, width):
    height = int(round(width / aspect))
    t = math.tan(math.radians(fov_v_deg) / 2.0)
    xs = ((np.arange(width) + 0.5) / width * 2.0 - 1.0) * t * aspect
    ys = (1.0 - (np.arange(height) + 0.5) / height * 2.0) * t
    d = fw[None, None, :] + xs[None, :, None] * r[None, None, :] + ys[:, None, None] * u[None, None, :]
    d /= np.linalg.norm(d, axis=2, keepdims=True)
    return sample_equirect(pano, d, pano_yaw)


def cmd_view(args):
    pano = read_hdr(args.pano)
    info = json.loads(Path(args.pano).with_suffix(".json").read_text())
    r, u, fw = camera_basis(info["yaw_deg"] + args.yaw, args.pitch)
    img = render_view(pano, info["yaw_deg"], r, u, fw, args.fov, args.aspect, args.width)
    Image.fromarray(tone_map(img, info)).save(args.out)
    print(f"{args.out}: yaw {args.yaw:+.1f}, pitch {args.pitch:+.1f}, fov {args.fov}")


def cmd_f10_check(args):
    pano = read_hdr(args.pano)
    info = json.loads(Path(args.pano).with_suffix(".json").read_text())
    fpk = Path(args.fpk)
    spot_path = Path(args.spot) if args.spot else fpk.with_suffix(".spot.json")
    spot = json.loads(spot_path.read_text())
    base = Path(args.out).with_suffix("")
    scene_base = Path(str(base) + "-f10")
    r = subprocess.run([str(FPK), "scene", str(fpk), str(scene_base), "--scale", "1"],
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(r.stderr)
    f10 = read_pfm(str(scene_base) + ".pfm")
    meta = json.loads(Path(str(scene_base) + ".json").read_text())
    cam = spot["camera"]
    fw = np.array(cam["forward"], np.float64)
    up = np.array(cam["up"], np.float64)
    rt = np.cross(up, fw)
    rt /= np.linalg.norm(rt)
    up = np.cross(fw, rt)
    h, w, _ = f10.shape
    view = render_view(pano, info["yaw_deg"], rt, up, fw, cam["fov_deg"], w / h, w)
    a = tone_map(f10, meta).astype(np.float32)
    b = tone_map(view, meta).astype(np.float32)
    rows = slice(0, int(h * args.rows))
    mse = float(np.mean((a[rows] - b[rows]) ** 2))
    psnr = 10 * math.log10(255.0 ** 2 / max(mse, 1e-9))
    la, lb = np.log(np.maximum(f10[rows], 1e-4)), np.log(np.maximum(view[rows], 1e-4))
    ratio = float(np.exp(np.median(lb - la)))
    diff = np.clip(np.abs(a - b) * 3.0, 0, 255)
    sheet = np.concatenate([a, b, diff], axis=1).astype(np.uint8)
    Image.fromarray(sheet).save(args.out)
    eye = np.array(cam["eye"])
    print(f"{args.out}: the F10 frame | the panorama seen with its camera | difference x3")
    print(f"  F10 camera {cam['fov_deg']:.1f} deg, eye {np.linalg.norm(eye - np.array(info['eye'])):.2f} m "
          f"from the panorama's centre; top {args.rows:.0%} of the picture: PSNR {psnr:.1f} dB, "
          f"scene values panorama / F10 median {ratio:.3f}")
    for ext in (".pfm",):
        Path(str(scene_base) + ext).unlink(missing_ok=True)


# -- is a candidate photo any good as a homespace? (`check <file.hdr>`) -------------------
# The method and its thresholds: 10.11.  Everything below works on a 2048-wide copy of the
# panorama (the floor pattern and the light on the original), with the camera `height` above the ground.
CHECK_W = 2048
MARKS = ("green", "amber", "red")
FAR_M = 100.0                  # a contact farther than this (or none found) counts as open


def mark_of(*marks):
    return max(marks, key=MARKS.index)


def work_image(pano):
    """The panorama at CHECK_W x CHECK_W / 2 (a box average when the size divides, else bilinear)."""
    h, w, _ = pano.shape
    if w == CHECK_W:
        return pano
    if w % CHECK_W == 0:
        f = w // CHECK_W
        return pano[:h // f * f, :w // f * f].reshape(h // f, f, CHECK_W, f, 3).mean(axis=(1, 3))
    chans = [np.asarray(Image.fromarray(pano[..., c].astype(np.float32), "F")
                        .resize((CHECK_W, CHECK_W // 2), Image.BILINEAR)) for c in range(3)]
    return np.stack(chans, axis=-1)


def box_h(a, k):
    """Circular box mean of width k (odd) along the azimuth."""
    p = k // 2
    ap = np.concatenate([a[:, -p:], a, a[:, :p]], axis=1) if p else a
    cs = np.concatenate([np.zeros_like(ap[:, :1], np.float64), np.cumsum(ap, axis=1, dtype=np.float64)], axis=1)
    return ((cs[:, k:] - cs[:, :-k]) / k).astype(np.float32)


def prefix_rows(a):
    return np.concatenate([np.zeros_like(a[:1], np.float64), np.cumsum(a, axis=0, dtype=np.float64)], axis=0)


def row_elevations(h):
    return (0.5 - (np.arange(h) + 0.5) / h) * 180.0


def contact_scores(img):
    """How much the picture changes going up each column, row by row below the horizon (-0.6 to -60
    degrees): d is the distance between the mean features just above and just below the row (log
    luminance, two chromaticities, horizontal and vertical gradient energy, in units of what a floor's
    own variation is), d2 the same against a window three times as tall above (a floor's own marks do
    not persist, a wall or a post does).  Windows grow with the distance from the horizon.  Also the
    columns' glare mask (lights 25x brighter than the floor)."""
    h, w, _ = img.shape
    lum = luminance(img)
    med = float(np.median(lum[h // 2:])) + 1e-9
    big = np.log(np.clip(lum, med * 1e-3, med * 6.0))       # a glare must not decide where a wall is
    ca = np.log(np.maximum(img[..., 0], 1e-5) / np.maximum(lum, 1e-5))
    cb = np.log(np.maximum(img[..., 2], 1e-5) / np.maximum(lum, 1e-5))
    gy = np.abs(np.diff(big, axis=0, prepend=big[:1]))
    gx = np.abs(np.diff(big, axis=1, prepend=big[:, -1:]))
    gxs = np.log(box_h(gx, 5) + 0.01)
    gys = np.log(box_h(gy, 5) + 0.01)
    feats = [box_h(f, 11) for f in (big, ca, cb, gxs, gys)]
    pre = [prefix_rows(f / s) for f, s in zip(feats, (0.25, 0.08, 0.08, 1.0, 1.0))]
    el = row_elevations(h)
    i_lo = int(round((0.5 + 60.0 / 180.0) * h))
    i_hi = int(round((0.5 + 0.6 / 180.0) * h))
    d = np.zeros((h, w), np.float32)
    d2 = np.zeros((h, w), np.float32)
    sl = np.zeros((h, w), np.float32)
    sl2 = np.zeros((h, w), np.float32)
    for i in range(i_hi, i_lo):
        win = max(2, int(round(float(np.clip(0.25 * -el[i], 0.35, 4.0)) / (180.0 / h))))
        a0, b1 = max(0, i - win), min(h, i + win)
        s = s2 = 0.0
        for p in pre:
            dn = (p[b1] - p[i]) / (b1 - i)
            s = s + ((p[i] - p[a0]) / (i - a0) - dn) ** 2
            a3 = max(0, i - 3 * win)
            s2 = s2 + ((p[i] - p[a3]) / (i - a3) - dn) ** 2
        d[i], d2[i] = np.sqrt(s), np.sqrt(s2)
        dn0 = (pre[0][b1] - pre[0][i]) / (b1 - i)
        sl[i] = ((pre[0][i] - pre[0][a0]) / (i - a0) - dn0) * 0.25
        sl2[i] = ((pre[0][i] - pre[0][a3]) / (i - a3) - dn0) * 0.25
    sat = (lum > 25.0 * med).astype(np.float32)
    sat = np.concatenate([sat[:, -10:], sat, sat[:, :10]], axis=1)       # circular padding of 10 columns
    ip = np.pad(np.cumsum(np.cumsum(sat, axis=0), axis=1), ((1, 0), (1, 0)))
    return d, d2, sl, sl2, el, i_lo, i_hi, ip


def find_contacts(img, thr=1.6, rel=4.0, thr2=2.5):
    """The ground-contact elevation of every column (NaN: none found), counting from the bottom:
    the first row where the picture changes strongly (a local maximum of d above thr and rel times
    the column's usual d; 4.5 or more below 32 degrees, where only a strong change is not the floor's own\n    line), the change persists above (d2) and no glare sits there (a floor light would look like a wall's foot)."""
    d, d2, sl, sl2, el, i_lo, i_hi, ip = contact_scores(img)
    h, w = d.shape
    base = np.median(d[i_hi:i_lo], axis=0)
    mid = d[i_hi + 1:i_lo - 1]
    near = np.clip((-el[i_hi + 1:i_lo - 1] - 12.0) / 20.0, 0.0, 1.0)[:, None]   # a near row needs a clearer change
    t = np.maximum(np.maximum(thr, rel * base)[None, :], 4.5 * near)
    cand = (mid > t) & (d2[i_hi + 1:i_lo - 1] > thr2) & (mid >= d[i_hi:i_lo - 2]) & (mid >= d[i_hi + 2:i_lo])
    rows = np.arange(i_hi + 1, i_lo - 1)
    win = np.maximum(2, np.round(np.clip(0.25 * -el[rows], 0.35, 4.0) / (180.0 / h)).astype(int))
    c = np.arange(w)
    r0, r1 = np.clip(rows - win, 0, h), np.clip(rows + win + 1, 0, h)
    glare = (ip[r1][:, c + 21] - ip[r0][:, c + 21] - ip[r1][:, c] + ip[r0][:, c]) >= 4.0
    cand &= ~glare
    hit = cand[::-1].argmax(axis=0)                                  # from the bottom upwards
    found = cand[::-1].any(axis=0)
    out = np.where(found, el[rows[::-1][hit]], np.nan)
    return out, {"sl": sl, "sl2": sl2, "el": el, "glare_ip": ip}


def contact_distances(e, height, median_cols=4):
    """metres per column: a contact's distance (height / tan(angle below the horizon)); open (no
    contact, or beyond FAR_M) = FAR_M; median-filtered over +-median_cols columns (the glare and
    the floor's own marks give single-column outliers; a 0.3 m post at 8 m is 2 degrees wide)."""
    d = np.where(np.isnan(e), FAR_M, height / np.tan(np.radians(-np.minimum(e, -0.05))))
    d = np.minimum(d, FAR_M)
    stack = np.stack([np.roll(d, k) for k in range(-median_cols, median_cols + 1)])
    return np.median(stack, axis=0)


def runs(mask):
    """[(start, stop)] of the True runs of a circular boolean array (stop exclusive, may exceed n)."""
    n = len(mask)
    if mask.all():
        return [(0, n)]
    if not mask.any():
        return []
    start = int(np.argmin(mask))
    m = np.roll(mask, -start)
    out, i = [], 0
    while i < n:
        if m[i]:
            j = i
            while j < n and m[j]:
                j += 1
            out.append((start + i, start + j))
            i = j
        else:
            i += 1
    return out


def az_deg(i, n):
    """Degrees right of the centre column for index i of n (the column's start)."""
    return ((i / n + 0.5) * 360.0 + 180.0) % 360.0 - 180.0


def item_clear_radius(dist):
    """1. Clear radius: the nearest thing standing on the ground, per 2 degrees of azimuth."""
    w = len(dist)
    per = w // 180
    bins = dist[:per * 180].reshape(180, per).min(axis=1)
    near = bins < 15.0
    spans = []
    for a, b in runs(near):
        seg = np.take(bins, np.arange(a, b), mode="wrap")
        spans.append({"az0": round(az_deg(a, 180), 1), "az1": round(az_deg(b, 180), 1), "width": (b - a) * 2,
                      "nearest_m": round(float(seg.min()), 1)})
    broad10 = max([s["width"] for s in spans if s["nearest_m"] < 10.0] or [0])
    share10, share15 = float((bins < 10.0).mean()), float(near.mean())
    if share15 == 0:
        mark = "green"
    elif broad10 >= 15 or share15 > 0.35:
        mark = "red"
    else:
        mark = "amber"
    return {"mark": mark, "min_m": round(float(bins.min()), 1), "p10_m": round(float(np.percentile(bins, 10)), 1),
            "median_m": round(float(np.median(bins)), 1), "share_under_10": round(share10, 3),
            "share_under_15": round(share15, 3), "widest_under_10_deg": broad10, "spans": spans, "bins": bins}


def topdown(lum, dist, height, radius=15.0, step=0.05):
    """The ground seen from above: lum sampled on a square grid (x right, z ahead; the panorama's
    centre column is +z), with the mask of points nearer than the column's contact (what is floor)."""
    n = int(round(2 * radius / step))
    g = (np.arange(n) + 0.5) * step - radius
    x, z = np.meshgrid(g, g[::-1])                          # row 0 = far ahead
    r = np.hypot(x, z)
    az = np.arctan2(x, z)                                   # right of ahead
    el = -np.arctan2(height, np.maximum(r, 1e-3))
    h, w = lum.shape
    px = np.mod((az / (2 * math.pi) + 0.5) * w - 0.5, w)
    py = np.clip((0.5 - el / math.pi) * h - 0.5, 0, h - 1.001)
    x0, y0 = px.astype(np.int64) % w, py.astype(np.int64)
    fx, fy = (px - np.floor(px)).astype(np.float32), (py - y0).astype(np.float32)
    x1 = (x0 + 1) % w
    v = (lum[y0, x0] * (1 - fx) + lum[y0, x1] * fx) * (1 - fy) + (lum[y0 + 1, x0] * (1 - fx) + lum[y0 + 1, x1] * fx) * fy
    col = np.clip(((az / (2 * math.pi) + 0.5) * len(dist)).astype(np.int64), 0, len(dist) - 1)
    floor = (r < dist[col] * 0.97) & (r > 0.05)
    return v, floor, r, az


def item_floor_pattern(td, floor, r, step=0.02, rmin=1.5, rmax=6.5, tau=0.14):
    """3. The strength of long joints in the floor, from 1.5 m to 6.5 m (the dome's flat floor; farther
    out one pixel of the photo spans more than 10 cm of ground): on a 2 cm top-down view a joint is a
    line darker than both its sides.  For 8 directions the log luminance is averaged over 22 cm along
    the line (grain averages away) and compared with the two lines 6 cm to either side; a pixel is a
    ridge when the smaller of the two differences exceeds `tau` (0.14, a 14 % dip) in some direction.
    Connected ridges at least 0.8 m long count; the score is their total length per square metre."""
    use = floor & (r > rmin) & (r < rmax)
    area = float(use.sum()) * step * step
    if area < 10.0:
        return {"mark": "red", "note": "less than 10 m2 of floor is seen", "area_m2": round(area, 1), "density": None}
    L = np.log(np.maximum(td, 1e-6)).astype(np.float32)
    best = np.zeros_like(L)
    for a in range(8):
        th = math.pi * a / 8
        ux, uy, nx, ny = math.cos(th), math.sin(th), -math.sin(th), math.cos(th)
        line = []
        for off in (0.0, 3.0, -3.0):
            acc = np.zeros_like(L)
            for t in range(-5, 6):
                acc += np.roll(L, (int(round(t * uy + off * ny)), int(round(t * ux + off * nx))), axis=(0, 1))
            line.append(acc / 11.0)
        best = np.maximum(best, np.minimum(line[1] - line[0], line[2] - line[0]))
    best[~use] = 0
    ys, xs = np.nonzero(best > tau)
    idx = -np.ones(best.shape, np.int64)
    idx[ys, xs] = np.arange(len(ys))
    parent = np.arange(len(ys))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    for dy, dx in ((0, 1), (1, 0), (1, 1), (1, -1)):
        y2, x2 = ys + dy, xs + dx
        ok = np.nonzero((y2 < best.shape[0]) & (x2 >= 0) & (x2 < best.shape[1]))[0]
        other = idx[y2[ok], x2[ok]]
        for i, j in zip(ok[other >= 0].tolist(), other[other >= 0].tolist()):
            ri, rj = find(i), find(j)
            if ri != rj:
                parent[ri] = rj
    n_lines, length, longest = 0, 0.0, 0.0
    if len(ys):
        roots = np.array([find(i) for i in range(len(ys))])
        order = np.argsort(roots, kind="stable")
        cuts = np.nonzero(np.diff(roots[order]))[0] + 1
        for grp in np.split(order, cuts):
            if len(grp) < 6:
                continue
            ext = math.hypot(float(np.ptp(ys[grp])), float(np.ptp(xs[grp]))) * step
            if ext >= 0.8:
                n_lines += 1
                length += ext
                longest = max(longest, ext)
    dens = length / area
    mark = "green" if dens < 0.20 else "amber" if dens < 0.45 else "red"
    return {"mark": mark, "lines": n_lines, "length_m": round(length, 1), "area_m2": round(area, 1),
            "density": round(dens, 3), "longest_m": round(longest, 1)}


def item_light(lum_full, td, floor, r, pano_lum):
    """4. Light: the large-scale contrast of the ground within 8 m (p90 / p10 of the luminance blurred
    over 0.5 m: hard sun patches and shadows), and the sky's brightest part."""
    use = floor & (r > 1.2) & (r < 8.0)
    k = 11
    cs = np.pad(np.cumsum(np.cumsum(td.astype(np.float64), axis=0), axis=1), ((1, 0), (1, 0)))
    blur = np.zeros_like(td)
    blur[k // 2:k // 2 + cs.shape[0] - k, k // 2:k // 2 + cs.shape[1] - k] = (cs[k:, k:] - cs[:-k, k:] - cs[k:, :-k] + cs[:-k, :-k]) / (k * k)
    vals = blur[use]
    vals = vals[vals > 0]
    contrast = float(np.percentile(vals, 90) / max(np.percentile(vals, 10), 1e-9)) if len(vals) > 100 else float("nan")
    h, w = pano_lum.shape
    el = row_elevations(h)
    sky = pano_lum[el > 3.0]
    sky_med = float(np.median(sky))
    peak = float(sky.max())
    plateau = int((sky >= 0.99 * peak).sum()) * (4096 * 2048) // (h * w)
    sun_az, sun_el = sky_light(np.repeat(pano_lum[..., None], 3, axis=2))
    has_sun = peak > 30.0 * sky_med and peak > 3.0 * float(np.percentile(sky, 99))
    clipped = bool(has_sun and plateau >= 150)
    mark = "green" if contrast < 2.0 else "amber" if contrast < 4.0 else "red"
    if clipped:
        mark = mark_of(mark, "amber")
    return {"mark": mark, "ground_contrast": round(contrast, 2), "sky_peak": round(peak, 3),
            "sky_median": round(sky_med, 4), "peak_over_median": round(peak / max(sky_med, 1e-9), 1),
            "direct_light": has_sun, "clipped": clipped, "plateau_px": plateau,
            "light_az_deg": sun_az, "light_el_deg": sun_el}


def tilt_estimate(img):
    """7b. The horizon's tilt: a vertical edge (a post, a facade's corner) is vertical in the
    panorama only when the camera was level; otherwise it leans, as tan(elevation) times a first
    harmonic of its azimuth.  The lean is the shift of the vertical-edge pattern between the
    rows 4-16 degrees above and below the horizon, in 22-degree windows around the circle, fitted
    with A cos(az) + B sin(az); the tilt is the fit's size (rough: +-1 degree; checked on a photo turned by
    known angles).  None when fewer than 6 windows agree."""
    h, w, _ = img.shape
    lum = np.log(np.maximum(luminance(img), 1e-5))
    gx = np.abs(np.diff(lum, axis=1, append=lum[:, :1]))
    el = row_elevations(h)
    top = gx[(el > 4) & (el < 16)].sum(axis=0)
    bot = gx[(el < -4) & (el > -16)].sum(axis=0)
    win, rng = 128, 10
    az, sh, wt = [], [], []
    for c0 in range(0, w, win // 2):
        idx = (np.arange(c0, c0 + win)) % w
        t = top[idx] - top[idx].mean()
        best, bs = -2.0, 0.0
        cors = []
        for s in range(-rng, rng + 1):
            b = np.roll(bot, -s)[idx]
            b = b - b.mean()
            cors.append(float((t * b).sum() / (np.sqrt((t * t).sum() * (b * b).sum()) + 1e-12)))
        cors = np.array(cors)
        j = int(cors.argmax())
        if cors[j] < 0.35 or j in (0, len(cors) - 1):
            continue
        den = cors[j - 1] - 2 * cors[j] + cors[j + 1]
        sub = 0.5 * (cors[j - 1] - cors[j + 1]) / den if den else 0.0
        az.append(((c0 + win / 2) / w - 0.5) * 2 * math.pi)
        sh.append((j - rng + sub) * (2 * math.pi / w))
        wt.append(cors[j])
    if len(az) < 6:
        return None
    az, sh, wt = np.array(az), np.array(sh), np.array(wt)
    m = np.stack([np.cos(az), np.sin(az)], axis=1) * wt[:, None]
    coef, *_ = np.linalg.lstsq(m, sh * wt, rcond=None)
    dtan = 2 * math.tan(math.radians(10.0)) / 1.4   # x1.4: a panorama tilted by 1 - 5 degrees measured 0.7 of it
    return float(math.degrees(math.hypot(*coef) / dtan)), len(az)
def item_flatness(e, aux, dist):
    """2. Ground flatness: steps and slopes between the camera and the first thing standing.  A
    step (a kerb, a stair) or a ramp shows as a persistent change of brightness (the same sign over a
    narrow and a wide window: 0.45 and 0.3 in ln units) in the floor's rows, 1 degree or more below
    the column's contact, away from lights; the score is the share of columns with one between 45
    and 6 degrees below the horizon.  Also where the far floor meets the horizon."""
    sl, sl2, el, ip = aux["sl"], aux["sl2"], aux["el"], aux["glare_ip"]
    h, w = sl.shape
    top = np.where(np.isnan(e), -0.6, e) - 1.0
    band = (el < -6.0) & (el > -45.0)
    rows = np.nonzero(band)[0]
    a = np.abs(sl[rows])
    ev = (a > 0.45) & (sl[rows] * sl2[rows] > 0) & (np.abs(sl2[rows]) > 0.3)
    ev[1:-1] &= (a[1:-1] >= a[:-2]) & (a[1:-1] >= a[2:])
    ev &= el[rows][:, None] < top[None, :]
    r0, r1 = np.clip(rows - 6, 0, h), np.clip(rows + 7, 0, h)
    c = np.arange(w)
    glare = (ip[r1][:, c + 21] - ip[r0][:, c + 21] - ip[r1][:, c] + ip[r0][:, c]) >= 1.0
    ev &= ~glare
    share = float(ev.any(axis=0).mean())
    far = dist >= 60.0
    far_el = float(np.median(e[far & ~np.isnan(e)])) if (far & ~np.isnan(e)).any() else None
    mark = "green" if share < 0.06 else "amber" if share < 0.30 else "red"
    return {"mark": mark, "step_share": round(share, 3), "far_floor_el_deg": None if far_el is None else round(far_el, 2),
            "open_share": round(float(far.mean()), 3)}


def item_boundary(bins):
    """6. Far boundary: the jumps of the contact distance around the circle (a factor of 1.6 or more
    between neighbouring 2-degree bins; adjacent jumps merge): the building corners and gaps."""
    lr = np.abs(np.log(np.maximum(np.roll(bins, -1), 1.0) / np.maximum(bins, 1.0)))
    jump = lr > math.log(1.6)
    n = len(runs(jump)) if jump.any() else 0
    mark = "green" if n <= 4 else "amber" if n <= 10 else "red"
    return {"mark": mark, "jumps": n}


def item_nadir(lum, height):
    """5. Nadir: the patch under the camera (r < 0.6 m, where a tripod was painted out) against the
    floor around it (0.8 - 1.6 m), on a 1 cm top-down view of the full-size panorama: its fine detail
    (mean gradient of the log luminance) as a fraction of the ring's, and the brightness step between
    the two (ln units)."""
    td, _, r, _ = topdown(lum, np.full(8, 1e3), height, radius=1.7, step=0.01)
    L = np.log(np.maximum(td, 1e-6))
    gy, gx = np.gradient(L)
    g = np.hypot(gx, gy)
    inner, ring = r < 0.6, (r > 0.8) & (r < 1.6)
    ratio = float(g[inner].mean() / max(g[ring].mean(), 1e-9))
    step = abs(float(L[inner].mean() - L[ring].mean()))
    mark = "green" if ratio >= 0.5 and step < 0.25 else "amber" if ratio >= 0.2 and step < 0.6 else "red"
    return {"mark": mark, "detail_ratio": round(ratio, 2), "brightness_step": round(step, 2)}


def item_basics(pano, img, tilt, light):
    """7. Basics: resolution, the tilt of the horizon, the HDR range."""
    h, w, _ = pano.shape
    lum = luminance(pano)
    res = "green" if w >= 4096 else "amber" if w >= 2048 else "red"
    if abs(w - 2 * h) > 2:
        res = "red"
    tmark = "amber" if tilt is None else "green" if tilt[0] < 1.5 else "amber" if tilt[0] < 4.0 else "red"
    mx = float(lum.max())
    p999 = float(np.percentile(lum[::2, ::2], 99.9))
    stops = math.log2(max(mx, 1e-9) / max(float(np.percentile(lum[::2, ::2], 1)), 1e-9))
    rmark = "green" if mx > 4.0 and not light["clipped"] else "amber"
    return {"mark": mark_of(res, tmark if tilt is not None else "green", rmark), "size": f"{w}x{h}", "resolution_mark": res,
            "tilt_deg": None if tilt is None else round(tilt[0], 2), "tilt_windows": None if tilt is None else tilt[1],
            "tilt_mark": tmark, "max": round(mx, 3), "p99_9": round(p999, 3), "range_stops": round(stops, 1),
            "range_mark": rmark}


def item_light_risk(img):
    """8. Night / dark scenes: what the panorama would give the car (ambient and reflections).  Scale-free
    (--match scales the median to FM4's rooms): the share of all light carried by
    the brightest 0.5 % of the sphere (a few point lights), the light from above and from the
    sides (cosine-weighted) against the median, and the median itself (the file's own scale)."""
    h, w, _ = img.shape
    lum = luminance(img).astype(np.float64)
    el = np.radians(row_elevations(h))
    cw = np.repeat(np.cos(el)[:, None], w, axis=1)
    order = np.argsort(lum.ravel())[::-1]
    wl, ww = (lum * cw).ravel()[order], cw.ravel()[order]
    cum_w = np.cumsum(ww) / ww.sum()
    top = int(np.searchsorted(cum_w, 0.005))
    tail = float(wl[:top + 1].sum() / wl.sum())
    med = float(np.median(lum[h // 2:]))
    up = np.maximum(np.sin(el), 0)[:, None] * cw
    e_up = float((lum * up).sum() / up.sum())
    e_side = float((lum * cw * cw).sum() / (cw * cw).sum())
    med_all = float(np.median(lum))
    mark = "green" if tail < 0.25 else "amber" if tail < 0.5 else "red"
    return {"mark": mark, "tail_share": round(tail, 3), "median": round(med_all, 4), "up_over_median": round(e_up / med_all, 2),
            "side_over_median": round(e_side / med_all, 2), "mean_over_median": round(float(lum.mean() / med_all), 2)}


def validate_against(dist_cols, room_key, front_deg=None):
    """The estimate against a room's hand-read ground line (homespaces.json: dome.ground_line, [azimuth
    right of the room's first view, elevation]; distance = height / tan(-elevation))."""
    j = json.loads((ROOT / "scripts" / "data" / "homespaces.json").read_text(encoding="utf-8"))
    room = [r for r in j["rooms"] if r.get("key") == room_key][0]
    gl = np.array(room["dome"]["ground_line"], float)
    front = room["source"]["front_deg"] if front_deg is None else front_deg
    height = room["source"]["height"]
    w = len(dist_cols)
    az_src = ((np.arange(w) + 0.5) / w - 0.5) * 360.0
    az_room = (az_src - front + 180.0) % 360.0 - 180.0
    el = np.interp(az_room, gl[:, 0], gl[:, 1])
    truth = np.minimum(height / np.tan(np.radians(-np.minimum(el, -0.3))), room["dome"].get("max_m", FAR_M))
    for ob in room["dome"].get("objects", []):      # posts, benches, planters stand nearer than the wall line
        if "az" not in ob:                           # (outlined objects: not used)
            continue
        inside = (az_room >= ob["az"][0]) & (az_room <= ob["az"][1])
        foot = max(ob["foot"])
        truth = np.where(inside, np.minimum(truth, height / math.tan(math.radians(-foot))), truth)
    est = np.minimum(dist_cols, room["dome"].get("max_m", FAR_M))
    lr = np.abs(np.log(est / truth))
    cl = truth < 40.0
    sectors = []
    for a0 in range(-180, 180, 30):
        s = (az_room >= a0) & (az_room < a0 + 30)
        sectors.append((a0, float(truth[s].min()), float(truth[s].max()), float(np.median(est[s]))))
    return {"truth_columns": int(w), "within_25pct": float((lr < math.log(1.25)).mean()),
            "within_25pct_under_40m": float((lr[cl] < math.log(1.25)).mean()), "median_abs_ln": float(np.median(lr)),
            "median_abs_ln_under_40m": float(np.median(lr[cl])),
            "close_hit": float(((est < 15.0) & (truth < 15.0)).sum() / max((truth < 15.0).sum(), 1)),
            "close_false": float(((est < 15.0) & (truth >= 15.0)).sum() / max((est < 15.0).sum(), 1)),
            "agree_15": float(((est < 15.0) == (truth < 15.0)).mean()), "agree_10": float(((est < 10.0) == (truth < 10.0)).mean()),
            "min_truth": float(truth.min()), "min_est": float(est.min()), "sectors": sectors, "room_az_of_col": az_room,
            "truth": truth, "front": front}


# -- the marked-up preview ---------------------------------------------------------------------------
def _font(size):
    from PIL import ImageFont
    for name in ("consola.ttf", "arial.ttf", "DejaVuSansMono.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


def draw_preview(img, e, dist, td_view, items, verdict_lines, height, out_path):
    from PIL import ImageDraw
    h, w, _ = img.shape
    lum = luminance(img)
    k = 0.5 / max(float(np.median(lum)), 1e-9)
    t = (np.clip(img * k / (1.0 + img * k), 0, 1) ** (1 / 2.2) * 255).astype(np.uint8).astype(np.float32)
    near = dist < 15.0
    vlo = int(round((0.5 - 20.0 / 180.0) * h))
    shade = np.where(dist < 10.0, 0.32, np.where(near, 0.18, 0.0))[None, :]
    t[vlo:] = t[vlo:] * (1 - shade[..., None]) + np.array([255, 30, 30], np.float32) * shade[..., None]
    pano_img = Image.fromarray(t.astype(np.uint8))
    d = ImageDraw.Draw(pano_img)
    ys = (0.5 - np.where(np.isnan(e), -np.degrees(np.arctan2(height, FAR_M)), e) / 180.0) * h
    for c in range(w):
        col = (255, 255, 0) if not np.isnan(e[c]) else (0, 255, 255)
        d.rectangle([c, ys[c] - 1, c, ys[c] + 1], fill=col)
    n_row = int(round((0.5 + math.degrees(math.atan2(height, 0.6)) / 180.0) * h))
    d.rectangle([2, n_row, w - 3, h - 2], outline=(255, 0, 255), width=3)
    f = _font(20)
    d.text((10, n_row + 6), "nadir patch (r < 0.6 m)", fill=(255, 0, 255), font=f)
    d.text((10, 8), "yellow: ground contact (cyan: none found, open)   red: stands within 15 m (dark: 10 m)", fill=(255, 255, 255), font=f)
    # the lower panel: a top-down map (+-20 m) and the verdict
    S = 640
    canvas = Image.new("RGB", (w, h + S + 20), (24, 24, 24))
    canvas.paste(pano_img, (0, 0))
    m = Image.fromarray(td_view).resize((S, S), Image.BILINEAR)
    md = ImageDraw.Draw(m)
    sc = S / 40.0
    for rr in (5, 10, 15, 20):
        md.ellipse([S / 2 - rr * sc, S / 2 - rr * sc, S / 2 + rr * sc, S / 2 + rr * sc], outline=(255, 255, 255))
        md.text((S / 2 + 4, S / 2 - rr * sc + 2), f"{rr} m", fill=(255, 255, 255), font=_font(14))
    az = ((np.arange(w) + 0.5) / w - 0.5) * 2 * math.pi
    for c in range(0, w, 2):
        rr = min(dist[c], 19.5)
        colr = (255, 40, 40) if dist[c] < 10 else (255, 190, 0) if dist[c] < 15 else (60, 220, 60)
        x, z = rr * math.sin(az[c]), rr * math.cos(az[c])
        md.ellipse([S / 2 + x * sc - 2, S / 2 - z * sc - 2, S / 2 + x * sc + 2, S / 2 - z * sc + 2], fill=colr)
    md.polygon([(S / 2, S / 2 - 8), (S / 2 - 5, S / 2 + 4), (S / 2 + 5, S / 2 + 4)], fill=(255, 0, 255))
    canvas.paste(m, (10, h + 10))
    ImageDraw.Draw(canvas).text((14, h + 14), "top-down: the floor and the contact line (ahead = up)", fill=(255, 255, 255), font=_font(14))
    cd = ImageDraw.Draw(canvas)
    f2 = _font(18)
    y = h + 14
    tint = {"green": (80, 220, 80), "amber": (255, 190, 0), "red": (255, 70, 70)}
    import textwrap
    for text, mk in verdict_lines:
        for part in (textwrap.wrap(text, 118, subsequent_indent="      ", break_long_words=False) or [""]):
            cd.text((680, y), part, fill=tint.get(mk, (230, 230, 230)), font=f2)
            y += 22
    canvas.save(out_path)


def photo_marks_text(res):
    """The report lines (text, mark) of a check result."""
    out = []
    cr, fl, fp, li, na, bd, ba, rk = (res[k] for k in ("clear", "flat", "pattern", "light", "nadir", "boundary", "basics", "risk"))
    out.append((f"1 Clear radius      {cr['mark'].upper():5} nearest {cr['min_m']} m, 10th pct {cr['p10_m']} m, median {cr['median_m']} m; "
                f"{cr['share_under_10']:.0%} of the azimuth under 10 m, {cr['share_under_15']:.0%} under 15 m", cr["mark"]))
    for s in cr["spans"][:8]:
        out.append((f"    {s['az0']:+.0f} to {s['az1']:+.0f} deg ({s['width']} deg wide): nearest {s['nearest_m']} m", cr["mark"]))
    if len(cr["spans"]) > 8:
        out.append((f"    ... and {len(cr['spans']) - 8} more spans", cr["mark"]))
    out.append((f"2 Ground flatness   {fl['mark'].upper():5} steps / slopes in the floor on {fl['step_share']:.0%} of the azimuth; "
                f"open far floor {fl['open_share']:.0%}, reaching " + ("the horizon" if fl["far_floor_el_deg"] is None else f"{fl['far_floor_el_deg']} deg below it"), fl["mark"]))
    if fp.get("density") is None:
        out.append((f"3 Floor pattern     {fp['mark'].upper():5} {fp['note']}", fp["mark"]))
    else:
        out.append((f"3 Floor pattern     {fp['mark'].upper():5} {fp['lines']} long joints, {fp['density']} m of joint per m2 "
                    f"(longest {fp['longest_m']} m) on {fp['area_m2']} m2 of floor, 1.5 - 6.5 m out", fp["mark"]))
    out.append((f"4 Light             {li['mark'].upper():5} ground contrast p90/p10 {li['ground_contrast']}; sky peak x{li['peak_over_median']} "
                f"the sky's median, " + ("clipped" if li["clipped"] else "direct light, not clipped" if li["direct_light"] else "no sun")
                + f"; brightest from {li['light_az_deg']:+.0f} deg, {li['light_el_deg']:.0f} up", li["mark"]))
    out.append((f"5 Nadir             {na['mark'].upper():5} detail {na['detail_ratio']}x the floor around it, brightness step {na['brightness_step']} ln", na["mark"]))
    out.append((f"6 Far boundary      {bd['mark'].upper():5} {bd['jumps']} jumps (x1.6 or more) of the contact distance around the circle", bd["mark"]))
    out.append((f"7 Basics            {ba['mark'].upper():5} {ba['size']} ({ba['resolution_mark']}); tilt "
                + ("not measurable" if ba["tilt_deg"] is None else f"{ba['tilt_deg']} deg ({ba['tilt_mark']}, {ba['tilt_windows']} windows)")
                + f"; max {ba['max']}, 99.9% {ba['p99_9']}, {ba['range_stops']} stops ({ba['range_mark']})", ba["mark"]))
    out.append((f"8 Night / light risk {rk['mark'].upper():5} the brightest 0.5 % of the sphere carries {rk['tail_share']:.0%} of the light; "
                f"from above {rk['up_over_median']}x, from the sides {rk['side_over_median']}x the median (file median {rk['median']})", rk["mark"]))
    return out


def cmd_check_photo(args):
    import time
    t0 = time.time()
    src = Path(args.pano)
    pano = read_hdr(src)
    img = work_image(pano)
    h, w, _ = img.shape
    e, aux = find_contacts(img)
    dist = contact_distances(e, args.height)
    bins_res = item_clear_radius(dist)
    lum_full = luminance(pano)
    td, floor, r, _ = topdown(lum_full, dist, args.height)
    light = item_light(lum_full, td, floor, r, luminance(img))
    tilt = tilt_estimate(img)
    res = {"clear": bins_res, "flat": item_flatness(e, aux, dist), "pattern": item_floor_pattern(*topdown(lum_full, dist, args.height, radius=7.0, step=0.02)[:3]),
           "light": light, "nadir": item_nadir(lum_full, args.height), "boundary": item_boundary(bins_res["bins"]),
           "basics": item_basics(pano, img, tilt, light), "risk": item_light_risk(img)}
    lines = photo_marks_text(res)
    marks = {k: v["mark"] for k, v in res.items()}
    names = {"clear": "clear radius", "flat": "ground flatness", "pattern": "floor pattern", "light": "light", "nadir": "nadir",
             "boundary": "far boundary", "basics": "basics", "risk": "night / light risk"}
    worst = mark_of(*marks.values())
    drivers = [names[k] for k, m in marks.items() if m == worst]
    verdict = {"green": "SUITABLE", "amber": "POSSIBLE with work (read the amber items)", "red": "NOT SUITABLE as it is"}[worst]
    head = f"{src.name}: {verdict} - the {worst} mark comes from: " + ", ".join(drivers) + f" (camera {args.height} m)"
    out_dir = Path(args.out) if args.out else src.parent
    out_dir.mkdir(parents=True, exist_ok=True)
    png = out_dir / f"check-{src.stem}.png"
    # the preview's top-down view: the panorama's own picture of the floor, +-20 m, tone-mapped
    td_big, _, _, _ = topdown(luminance(img), dist, args.height, radius=20.0, step=0.1)
    tv = (np.clip(td_big * (0.5 / max(float(np.median(luminance(img))), 1e-9)) / (1 + td_big * (0.5 / max(float(np.median(luminance(img))), 1e-9))), 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
    tv = np.stack([tv] * 3, axis=-1)
    draw_preview(img, e, dist, tv, [], [(head, worst)] + [("", worst)] + lines, args.height, png)
    print(head)
    print()
    for text, _ in lines:
        print(text)
    if args.truth:
        v = validate_against(dist, args.truth, args.front)
        print()
        print(f"validation against {args.truth}'s hand-read ground line (front {v['front']:+.0f} deg, {v['truth_columns']} columns):")
        print(f"  within 25 % of the hand-read distance: {v['within_25pct']:.0%} of all columns, {v['within_25pct_under_40m']:.0%} of those "
              f"whose wall is under 40 m; median error x{math.exp(v['median_abs_ln_under_40m']):.2f} (under 40 m)")
        print(f"  walls under 15 m: found {v['close_hit']:.0%} of them; {v['close_false']:.0%} of the estimated near columns are not near in the hand reading")
        print(f"  the same side of 10 m in {v['agree_10']:.0%} of the columns, of 15 m in {v['agree_15']:.0%}")
        print(f"  nearest: hand-read {v['min_truth']:.1f} m, estimated {v['min_est']:.1f} m")
        for a0, tmin, tmax, emed in v["sectors"]:
            print(f"  {a0:+4d}..{a0 + 30:+4d} deg: hand-read {tmin:5.1f} - {tmax:5.1f} m, estimated (median) {emed:5.1f} m")
    print()
    print(f"preview {png} ({time.time() - t0:.1f} s)")
    return 0


def cmd_check(args):
    """`check <file.hdr>`: is this photo any good as a homespace; with an F10 frame and an output
    picture after it: the old F10 view check."""
    if args.rest:
        if len(args.rest) != 2:
            raise SystemExit("check <pano.hdr> <frame-N.fpk> <out.png> is the F10 view check; check <file.hdr> the photo check")
        args.fpk, args.out = args.rest
        return cmd_f10_check(args)
    return cmd_check_photo(args)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("faces")
    p.add_argument("capture")
    p.add_argument("--scale", type=int, default=3)
    p = sub.add_parser("stitch")
    p.add_argument("capture")
    p.add_argument("out")
    p.add_argument("--width", type=int, default=4096)
    p.add_argument("--scale", type=int, default=3)
    p.add_argument("--keep", action="store_true")
    p = sub.add_parser("soften")
    p.add_argument("pano")
    p.add_argument("out", nargs="?")
    p.add_argument("--strength", type=float, default=1.0, help="0 keeps the glare, 1 takes it out")
    p.add_argument("--grain", type=float, default=6.0,
                   help="mm: the floor's grain smoothed around the azimuth to this (0: not at all)")
    p.add_argument("--no-floor-smoothing", action="store_true",
                   help="leave the floor as it is (a sharp photo on a dome shaped like its place)")
    p = sub.add_parser("view")
    p.add_argument("pano")
    p.add_argument("out")
    p.add_argument("--yaw", type=float, default=0.0)
    p.add_argument("--pitch", type=float, default=0.0)
    p.add_argument("--fov", type=float, default=60.0)
    p.add_argument("--aspect", type=float, default=16 / 9)
    p.add_argument("--width", type=int, default=1280)
    p = sub.add_parser("check")
    p.add_argument("pano")
    p.add_argument("rest", nargs="*", help="<frame-N.fpk> <out.png>: the F10 view check")
    p.add_argument("--spot")
    p.add_argument("--rows", type=float, default=1.0, help="compare the top fraction of the picture")
    p.add_argument("--height", type=float, default=1.2, help="the photo check: the camera's height above the ground, m")
    p.add_argument("--out", help="the photo check: the folder for check-<name>.png (default: next to the file)")
    p.add_argument("--truth", help="the photo check: compare with a room's hand-read ground line (homespaces.json key)")
    p.add_argument("--front", type=float, help="the photo check: that room's first view, degrees (default: its json)")
    p = sub.add_parser("import")
    p.add_argument("src")
    p.add_argument("out")
    p.add_argument("--height", type=float, required=True,
                   help="the camera's height above the ground, metres (from objects of known size)")
    p.add_argument("--front", type=float, default=0.0,
                   help="degrees right of the source's centre column: the menus' default view")
    p.add_argument("--match", help="HomeSpaceNN: scale to the median luminance of FM4's own room")
    p.add_argument("--gain", type=float, default=1.0, help="a further brightness factor")
    p.add_argument("--clip", type=float, default=0.0, help="cap the values (e.g. an unclipped sun); 0: no cap")
    p.add_argument("--width", type=int, default=4096)
    p.add_argument("--credit", default="")
    p.add_argument("--url", default="")
    p.add_argument("--licence", default="")
    args = ap.parse_args()
    return {"faces": cmd_faces, "stitch": cmd_stitch, "soften": cmd_soften, "view": cmd_view,
            "check": cmd_check, "import": cmd_import}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
