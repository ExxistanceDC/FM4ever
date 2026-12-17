#!/usr/bin/env python3
"""Forza Horizon / Horizon 2 / Forza Motorsport
3 digital-dash scenes for Forza Motorsport 4.

A car's digital cluster is the scene triplet DigitalGauge\\Dash_<MediaName>.bgf / .bsg / .fbf plus its
.xds textures.  The .bsg and the textures are FM4's format already; the .fbf is revision 0x3F0 in the
Horizon games and 0x3EF in FM4, and both .fbf and .bgf name fonts FM4 does not have (horizon_dgN).
Evidence and byte layouts

Forza Motorsport 3: the scene is found through the car's Data_Car.GaugeID -> List_DigitalGauges
MediaName (Dash_<name>), in disc 1's Media\\DigitalGauges\\Dash_<name>.zip or a package's
media\\DigitalGauges\\Dash_<name>\\.  Its .bgf and .bsg are FM4's format (byte-identical to FM4's own for the
same design); the .fbf is revision 0x3EE: per text node a default text (FM4: empty) and no u8 0 after the
node's u8 1 (FM4 has one there in all 2,024 text nodes of its 390 scenes), and its textures are named
GAME:\\MEDIA\\UI\\TEXTURES\\UI4\\DASHBOARDS\\<folder>\\<NAME>.TGA (FM3's Media\\UI\\Textures.zip, or a
package's media\\ui\\textures\\).  FM4 renames each to GAME:\\MEDIA\\CARS\\SHARED\\DASHBOARDS\\[<folder>\\]<NAME>.TGA
when its Shared.zip has the texture, else GAME:\\MEDIA\\CARS\\<CAR>\\DIGITALGAUGE\\<NAME>.TGA with the
texture copied into the car's folder (FM3's .xds with FM4's header, fm3conv.patch_xds).  Of the
200 FM3 / FM4 pairs, 86 come out byte-identical and 24 differ only where FM4 named a copy of a shared
texture in the car's folder (both forms are in FM4's scenes); the other 90 are designs FM4 changed (other
names, colours, layouts).

    python hzdash.py fbf <in.fbf> <out.fbf>      down-convert one .fbf (0x3F0 -> 0x3EF)
    python hzdash.py bgf <in.bgf> <out.bgf>      rename the fonts of one .bgf
    python hzdash.py info <file.fbf|.bgf>        revision, text nodes, fonts
    python hzdash.py selftest [--list]           convert every Horizon / Horizon 2 dash scene (discs and
                                                 Horizon's downloads); for every car whose FM4 version (disc,
                                                 disc 2 and download packs) has a dash too, compare with FM4's
                                                 own bytes (110 of the 153 pairs byte-identical,
                                                 the rest other designs or other fonts; hzbatch.py verify
                                                 runs it too); then the same for every FM3 dash scene under
                                                 --fm3-root (data\\fm3) when there are any

Text node of an .fbf, after the node's name (all big-endian, strings u32-length-prefixed):
    u32 0, str default text (FM4: empty), str "" or "NLOC", f32 0.25, f32 0.25, str font name,
    u32 point size, 3 x u32, 16 bytes, u8 1, then in 0x3F0 only one f32 (meaning unknown; dropped),
    then u8 0 (0x3EF and 0x3F0; FM3's 0x3EE has none).
The .bgf string pool (font names, default texts, contract strings) starts at 0x8C and has its byte size
in the u32 at 0x88, the only header field that follows the pool (where the same design names other fonts
in the two games, the headers differ only in that u32).

Stdlib only.  Every function raises DashError on anything it does not expect.
"""
import argparse
import re
import struct
import sys
from pathlib import Path

REV_HORIZON, REV_FM4, REV_FM3 = 0x3F0, 0x3EF, 0x3EE
BGF_MAGIC = b"\x01\x04\x00\x00\x00\x1aAnarkBGF"
BGF_POOL_SIZE_AT = 0x88
BGF_POOL_START = 0x8C
# FM4's five dash fonts as its scenes name them (Media\UI\Fonts.zip dg1..dg5_vector_aa.dt, fontmap.xml)
FM4_FONTS = {1: b"dg1_arial bold", 2: b"dg2_lcd bold", 3: b"dg3_moire bold", 4: b"dg4_pf_ronda_seven",
             5: b"dg5_quartzms"}
# every other font name FM4's own 210 disc dashes use, and "arial" (fontmap.xml maps it to DG1; Horizon's
# Bentley and Genesis scenes use it): kept as they are
FM4_OTHER_FONTS = (b"arial", b"arial bold", b"lcd bold", b"a_endurancepro", b"b_swiss_721_medium medium")
HZ_FONT = re.compile(rb"horizon_dg([1-5])")
# Horizon's two UI-font names (Mercedes S65 AMG: horizon_a; BMW M6 '13: horizon_c, static unit labels).
# FM4's fontmap has A and B families but no C; [I] the nearest FM4 scene names of those families.
HZ_OTHER_FONTS = {b"horizon_a": b"a_endurancepro", b"horizon_c": b"b_swiss_721_medium medium"}
KNOWN_FONTS = tuple(FM4_FONTS.values()) + FM4_OTHER_FONTS + tuple(HZ_OTHER_FONTS) + \
    tuple(b"horizon_dg%d" % i for i in range(1, 6))
# a u32-length-prefixed known font name
FONT_STR = re.compile(b"|".join(re.escape(struct.pack(">I", len(f)) + f) for f in
                                sorted(KNOWN_FONTS, key=len, reverse=True)) + rb"(?![\x20-\x7e])")
# text node from the u32 0 after the name to the font name's length byte
NODE_ANCHOR = b"\x3e\x80\x00\x00\x3e\x80\x00\x00"            # f32 0.25, f32 0.25
# (the default text may hold CR LF, the Jeep's "SW\r\n", or UTF-8, the BMW M6's and S65's degree sign)
TEXT_NODE = re.compile(rb"\x00\x00\x00\x00\x00\x00\x00([\x00-\x7f])([\x09-\x7e\x80-\xff]*)"
                       rb"(\x00\x00\x00\x00|\x00\x00\x00\x04NLOC)" + re.escape(NODE_ANCHOR) +
                       rb"\x00\x00\x00([\x01-\x3f])", re.S)
NODE_TAIL = 32                                  # point size, 3 x u32, 16 bytes; then u8 1 (+ f32 in 0x3F0)
# self-test: converted .fbf byte-identical to FM4's own scene of the same car (110 of the
# 153 pairs; of the other 43, 35 are other designs and 8 the same design with other fonts)
EXPECT_EXACT = 110
# the same for FM3's scenes (the 265 of FM3's disc 1 and of its packages, Ultimate Collection's
# included): of the 200 pairs, 86 byte-identical, 24 the same design with some textures FM4 copied into the
# car's folder instead of naming its Shared.zip; checked when the extraction has them all
FM3_PAIRS_ALL, FM3_EXPECT_EXACT = 200, 86


class DashError(Exception):
    pass


def font_map(name):
    """FM4 font name for a scene font name (FM4's own names pass)."""
    m = HZ_FONT.fullmatch(name)
    if m:
        return FM4_FONTS[int(m.group(1))]
    if name in HZ_OTHER_FONTS:
        return HZ_OTHER_FONTS[name]
    if name in FM4_FONTS.values() or name in FM4_OTHER_FONTS:
        return name
    raise DashError(f"unknown dash font {name!r}")


def font_names(data):
    """[(offset of the u32 length, name)] of every u32-prefixed known font name in `data`."""
    return [(m.start(), m.group(0)[4:]) for m in FONT_STR.finditer(data)]


def text_nodes(data, revision):
    """[(match, font name, font end)] of every text node; checked against the count of the node anchor
    (two f32 0.25) and of the font names in the file."""
    nodes = []
    for m in TEXT_NODE.finditer(data):
        if len(m.group(2)) != m.group(1)[0]:
            continue
        flen = m.group(4)[0]
        fend = m.end() + flen
        font = data[m.end():fend]
        if font not in KNOWN_FONTS:
            raise DashError(f"text node at {m.start():#x}: font name {font!r} not recognised")
        tail = fend + NODE_TAIL
        if tail >= len(data) or data[tail] != 1:
            raise DashError(f"text node at {m.start():#x}: no u8 1 at font end + {NODE_TAIL}")
        if revision == REV_HORIZON and tail + 5 > len(data):
            raise DashError(f"text node at {m.start():#x}: truncated before its float32")
        nodes.append((m, font, fend))
    fonts = font_names(data)
    if len(nodes) != len(fonts):
        raise DashError(f"{len(nodes)} text nodes but {len(fonts)} font names")
    anchors = data.count(NODE_ANCHOR)
    if anchors != len(nodes):
        raise DashError(f"{len(nodes)} text nodes but {anchors} text-node anchors (f32 0.25, 0.25)")
    if [f for _, f, _ in nodes] != [f for _, f in fonts]:
        raise DashError("text nodes and font names do not pair up")
    return nodes


def horizon_fonts_left(data):
    """The first Horizon font name in `data` (horizon_dg anywhere, horizon_a / _c as a string), or None."""
    if b"horizon_dg" in data:
        return "a horizon_dg string"
    for f in HZ_OTHER_FONTS:
        if struct.pack(">I", len(f)) + f in data:
            return f"the font name {f.decode()}"
    return None


def revision(data):
    if len(data) < 8:
        raise DashError("too short for an .fbf")
    return struct.unpack_from(">I", data, 0)[0]


def fbf_down(data):
    """(bytes, text node count): Horizon's 0x3F0 .fbf as FM4's 0x3EF.  Per text node the default text
    becomes empty, the trailing float32 is dropped and the font name is mapped to FM4's."""
    rev = revision(data)
    if rev != REV_HORIZON:
        raise DashError(f"revision {rev:#x}, expected {REV_HORIZON:#x}")
    nodes = text_nodes(data, rev)
    out = bytearray(struct.pack(">I", REV_FM4))
    pos = 4
    for m, font, fend in nodes:
        out += data[pos:m.start()]
        new_font = font_map(font)
        out += b"\x00" * 8                                  # u32 0, empty default text
        out += m.group(3) + b"\x3e\x80\x00\x00\x3e\x80\x00\x00" + struct.pack(">I", len(new_font)) + new_font
        tail = fend + NODE_TAIL + 1
        out += data[fend:tail]                              # point size .. u8 1
        pos = tail + 4                                      # the float32 FM4 does not have
    out += data[pos:]
    out = bytes(out)
    left = horizon_fonts_left(out)
    if left:
        raise DashError(f"{left} is left after the conversion")
    check = text_nodes(out, REV_FM4)
    if len(check) != len(nodes) or any(m.group(1)[0] for m, _, _ in check):
        raise DashError("the converted file does not re-read as the same text nodes with empty defaults")
    return out, len(nodes)


def bgf_fonts(data):
    """(bytes, renamed count): the .bgf with its font names mapped to FM4's and the pool size fixed."""
    if not data.startswith(BGF_MAGIC):
        raise DashError("not an AnarkBGF file")
    size = struct.unpack_from(">I", data, BGF_POOL_SIZE_AT)[0]
    end = BGF_POOL_START + size
    if end > len(data):
        raise DashError(f"string pool size {size:#x} runs past the file end")
    pool, rest = data[BGF_POOL_START:end], data[end:]
    left = horizon_fonts_left(data[:BGF_POOL_START]) or horizon_fonts_left(rest)
    if left:
        raise DashError(f"{left} outside the string pool")
    out, pos, n = bytearray(), 0, 0
    # the pool is a run of u32-length-prefixed strings; walk it so a rename cannot hit a substring
    while pos < len(pool):
        if pos + 4 > len(pool):
            raise DashError(f"string pool: truncated length at {BGF_POOL_START + pos:#x}")
        ln = struct.unpack_from(">I", pool, pos)[0]
        s = pool[pos + 4:pos + 4 + ln]
        if len(s) != ln:
            raise DashError(f"string pool: string at {BGF_POOL_START + pos:#x} runs past the pool")
        if HZ_FONT.fullmatch(s) or s in HZ_OTHER_FONTS:
            s = font_map(s)
            n += 1
        out += struct.pack(">I", len(s)) + s
        pos += 4 + ln
    left = horizon_fonts_left(bytes(out))
    if left:
        raise DashError(f"{left} is left in the string pool")
    new = bytearray(data[:BGF_POOL_START]) + out + rest
    struct.pack_into(">I", new, BGF_POOL_SIZE_AT, len(out))
    return bytes(new), n


# ----------------------------------------------------------------------------------------------
# Forza Motorsport 3 scenes

FM3_TEXTURE = re.compile(rb"GAME:\\MEDIA\\UI\\TEXTURES\\UI4\\DASHBOARDS\\([^\\\x00]+)\\([\x21-\x5b\x5d-\x7e]+?)\.TGA",
                         re.I)
# FM4's dash textures in media\cars\Shared.zip (dashboards\...), as its scenes name them
FM4_SHARED_PATH = b"GAME:\\MEDIA\\CARS\\SHARED\\DASHBOARDS\\"
# every u32-length-prefixed texture path of an .fbf (for telling path-only differences apart)
ANY_TEXTURE_STR = re.compile(rb"\x00\x00\x00[\x10-\x7f]GAME:\\[\x20-\x7e]*?\.TGA")


def fm3_texture_refs(fbf):
    """[(folder, NAME)] an FM3 scene loads (GAME:\\MEDIA\\UI\\TEXTURES\\UI4\\DASHBOARDS\\<folder>\\<NAME>.TGA;
    on FM3's disc UI4\\Dashboards\\<folder>\\<name>.xds in Media\\UI\\Textures.zip, any case), in file order,
    each once."""
    seen = []
    for m in FM3_TEXTURE.finditer(fbf):
        k = (m.group(1).decode(), m.group(2).decode())
        if k not in seen:
            seen.append(k)
    return seen


def fm4_shared_path(folder, name, shared):
    """FM4's path for an FM3 dash texture its Shared.zip has, else None.  shared: {lower-case path under
    Shared.zip's dashboards/ (no extension): its spelling}.  FM4 keeps the FM3 folder where Shared.zip has it
    (MFD_Oval\\, MFD_Square01\\), else the texture sits at the top (HON_18_NSX_05_TXT_KM: FM3's folder is
    HON_8_NSX_05) [V: the 27 FM3 / FM4 pairs that differ only in texture paths]."""
    for key in (f"{folder}/{name}".lower(), name.lower()):
        if key in shared:
            return FM4_SHARED_PATH + shared[key].replace("/", "\\").upper().encode() + b".TGA"
    return None


def fbf_from_fm3(data, media, shared):
    """(bytes, text node count, {(folder, NAME): None for FM4's shared copy | the car's texture name}):
    FM3's 0x3EE .fbf as FM4's 0x3EF for the car `media`.  Per text node the default text becomes empty and
    the u8 0 FM4 has after the node's u8 1 is added; each texture path becomes FM4's (fm4_shared_path), or
    the car's own GAME:\\MEDIA\\CARS\\<MEDIA>\\DIGITALGAUGE\\<NAME>.TGA for a texture the caller copies into
    the car's digitalgauge\\ folder as <name>.xds."""
    rev = revision(data)
    if rev != REV_FM3:
        raise DashError(f"revision {rev:#x}, expected FM3's {REV_FM3:#x}")
    nodes = text_nodes(data, rev)
    out = bytearray(struct.pack(">I", REV_FM4))
    pos = 4
    for m, font, fend in nodes:
        if font_map(font) != font:
            raise DashError(f"font {font!r} is not one of FM4's")
        tail = fend + NODE_TAIL + 1
        out += data[pos:m.start()] + b"\x00" * 8 + data[m.start(3):tail] + b"\x00"
        pos = tail
    out += data[pos:]
    data, out, pos = bytes(out), bytearray(), 0
    placed = {}
    for m in FM3_TEXTURE.finditer(data):
        s = m.start()
        n = struct.unpack_from(">I", data, s - 4)[0] if s >= 4 else -1
        if n != len(m.group()):
            raise DashError(f"texture path at {s:#x}: its length field {n} is not the path's ({len(m.group())})")
        folder, name = m.group(1).decode(), m.group(2).decode()
        new = fm4_shared_path(folder, name, shared)
        placed[(folder, name)] = None if new else name
        if new is None:
            new = b"GAME:\\MEDIA\\CARS\\" + media.upper().encode() + b"\\DIGITALGAUGE\\" + name.upper().encode() + b".TGA"
        out += data[pos:s - 4] + struct.pack(">I", len(new)) + new
        pos = m.end()
    out += data[pos:]
    out = bytes(out)
    if b"\\UI4\\DASHBOARDS\\" in out.upper():
        raise DashError("an FM3 texture path is left after the conversion")
    check = text_nodes(out, REV_FM4)
    if len(check) != len(nodes) or any(m.group(1)[0] for m, _, _ in check):
        raise DashError("the converted file does not re-read as the same text nodes with empty defaults")
    return out, len(nodes), placed


def fm4_shared_names(fm4_root):
    """{lower-case path under dashboards/ without .xds: its spelling} of FM4's media\\cars\\Shared.zip."""
    from fzip import FZip
    p = Path(fm4_root) / "media" / "cars" / "Shared.zip"
    if not p.is_file():
        raise DashError(f"no {p} (FM4's shared dash textures)")
    z = FZip(p)
    out = {}
    for info in z.zip.infolist():
        fn = info.filename.replace("\\", "/")
        if fn.lower().startswith("dashboards/") and fn.lower().endswith(".xds"):
            rel = fn[len("dashboards/"):-4]
            out[rel.lower()] = rel
    z.close()
    return out


def fm3_scene_sources(fm3_root):
    """{lower-case dash name (Dash_<x>): {'.fbf'|'.bgf'|'.bsg': Path or (zip Path, member)}} of an FM3
    extraction: disc 1's Media\\DigitalGauges\\Dash_<x>.zip, then the packages' media\\DigitalGauges\\Dash_<x>\\
    (a scene on the disc wins; packages in name order)."""
    from fzip import FZip
    root = Path(fm3_root)
    out = {}
    dg = root / "disc1" / "Media" / "DigitalGauges"
    for zp in sorted(dg.glob("*.zip")) if dg.is_dir() else []:
        z = FZip(zp)
        sc = {}
        for info in z.zip.infolist():
            stem, _, ext = info.filename.lower().rpartition(".")
            if ext in ("fbf", "bgf", "bsg") and stem == zp.stem.lower():
                sc["." + ext] = (zp, info.filename)
        z.close()
        if ".fbf" in sc:
            out.setdefault(zp.stem.lower(), sc)
    for d in sorted(root.glob("packs/*/[Mm]edia/[Dd]igital[Gg]auges/*")):
        if not d.is_dir():
            continue
        sc = {}
        for f in d.iterdir():
            if f.is_file() and f.suffix.lower() in (".fbf", ".bgf", ".bsg") and f.stem.lower() == d.name.lower():
                sc[f.suffix.lower()] = f
        if ".fbf" in sc:
            out.setdefault(d.name.lower(), sc)
    return out


def fm3_scene_source(fm3_root, name):
    """fm3_scene_sources' entry of one scene (Dash_<x>, any case), or None; opens no other scene's file
    (FM4ever Setup stages only the files the converters read)."""
    from fzip import FZip
    root = Path(fm3_root)
    low = name.lower()
    dg = root / "disc1" / "Media" / "DigitalGauges"
    zp = next((p for p in (dg.iterdir() if dg.is_dir() else []) if p.name.lower() == f"{low}.zip"), None)
    if zp is not None:
        z = FZip(zp)
        sc = {}
        for info in z.zip.infolist():
            stem, _, ext = info.filename.lower().rpartition(".")
            if ext in ("fbf", "bgf", "bsg") and stem == low:
                sc["." + ext] = (zp, info.filename)
        z.close()
        if ".fbf" in sc:
            return sc
    for d in sorted(root.glob("packs/*/[Mm]edia/[Dd]igital[Gg]auges/*")):
        if d.name.lower() == low and d.is_dir():
            sc = {f.suffix.lower(): f for f in d.iterdir()
                  if f.suffix.lower() in (".fbf", ".bgf", ".bsg") and f.stem.lower() == low}
            if ".fbf" in sc:
                return sc
    return None


def read_source(src):
    """Bytes of a fm3_scene_sources / fm3_texture_sources entry."""
    if isinstance(src, tuple):
        from fzip import FZip
        z = FZip(src[0])
        try:
            return z.read(src[1])
        finally:
            z.close()
    return Path(src).read_bytes()


def fm3_texture_source(fm3_root, folder, name):
    """Where FM3 keeps a dash texture (Path or (zip Path, member)), or None: disc 1's Media\\UI\\Textures.zip
    UI4\\Dashboards\\<folder>\\<name>.xds, then a package's media\\ui\\textures\\UI4\\Dashboards\\ (any case)."""
    from fzip import FZip
    root = Path(fm3_root)
    want = f"ui4/dashboards/{folder}/{name}.xds".lower()
    tz = root / "disc1" / "Media" / "UI" / "Textures.zip"
    if tz.is_file():
        z = FZip(tz)
        try:
            for info in z.zip.infolist():
                if info.filename.replace("\\", "/").lower() == want:
                    return (tz, info.filename)
        finally:
            z.close()
    for d in sorted(root.glob("packs/*")):
        for p in d.glob("[Mm]edia/[Uu][Ii]/[Tt]extures/*/*/*/*"):
            rel = "/".join(p.parts[-4:]).lower()
            if rel == want and p.is_file():
                return p
    return None


TEXTURE_REF = re.compile(rb"GAME:\\MEDIA\\CARS\\([^\\\x00]+)\\DIGITALGAUGE\\([\x21-\x5b\x5d-\x7e]+?)\.TGA", re.I)
SHARED_REF = re.compile(rb"GAME:\\MEDIA\\CARS\\SHARED\\DASHBOARDS\\([\x21-\x7e]+?)\.TGA", re.I)


def fbf_for_car(data, old, new):
    """(bytes, {old texture name: new}) of an FM4 .fbf whose car textures (GAME:\\MEDIA\\CARS\\<old>\\DIGITALGAUGE\\
    <name>.TGA) are moved to car `new`'s folder, `old` in a texture's name made `new` too (FM4's own scenes name their
    labels <car>_abs_label...). Every path is a u32-length-prefixed string (fbf_from_fm3 writes them so, FM3's ports
    load them in game); the length is rewritten. A path to another car's folder, or a length that does not match,
    raises DashError."""
    o_up, n_up = old.upper().encode(), new.upper().encode()
    names = {}
    for m in TEXTURE_REF.finditer(data):
        if m.group(1).upper() != o_up:
            raise DashError(f"texture path at {m.start():#x} is in another car's folder ({m.group(1).decode()})")
        names[m.group(2).decode().lower()] = m.group(2).upper().replace(o_up, n_up).decode().lower()
    # every length-prefixed string naming the car: the paths, and each texture's own name (u32 length, then the text)
    spans, low = [], data.upper()
    for m in re.finditer(re.escape(o_up), low):
        o = m.start()
        for st in range(o, max(3, o - 255) - 1, -1):
            n = struct.unpack_from(">I", data, st - 4)[0]
            if st + n >= m.end() and n <= 512 and all(0x20 <= b < 0x7f for b in data[st:st + n]):
                if not spans or spans[-1][0] != st:
                    spans.append((st, n))
                break
        else:
            raise DashError(f"{old} at {o:#x} is not inside a length-prefixed string")
    out, pos = bytearray(), 0
    for st, n in spans:
        text = data[st:st + n]
        text = re.sub(re.escape(o_up), lambda _: n_up, text, flags=re.I)
        out += data[pos:st - 4] + struct.pack(">I", len(text)) + text
        pos = st + n
    out += data[pos:]
    out = bytes(out)
    if o_up in out.upper():
        raise DashError(f"{old} is still named in the scene after the move")
    return out, names


def shared_refs(fbf):
    """[path under Shared.zip's dashboards/ (no extension, lower case, '/')] a scene loads from FM4's
    Shared.zip."""
    return sorted({m.group(1).decode().replace("\\", "/").lower() for m in SHARED_REF.finditer(fbf)})


def texture_refs(fbf):
    """[(car folder, texture name)] the scene loads: GAME:\\MEDIA\\CARS\\<car>\\DIGITALGAUGE\\<name>.TGA,
    on disc <name>.xds in that folder."""
    return sorted({(m.group(1).decode(), m.group(2).decode()) for m in TEXTURE_REF.finditer(fbf)})


def check_fm4(name, data, defaults=False):
    """A converted scene file as FM4 reads it (for hzcar.py verify): [problems].  defaults: text nodes may keep a
    default text (xamldash's static texts, per car)."""
    low = name.lower()
    try:
        left = horizon_fonts_left(data)
        if left:
            return [f"{left} in the file"]
        if low.endswith(".fbf"):
            rev = revision(data)
            if rev != REV_FM4:
                return [f"revision {rev:#x}, not FM4's {REV_FM4:#x}"]
            nodes = text_nodes(data, rev)
            if not defaults and any(m.group(1)[0] for m, _, _ in nodes):
                return ["a text node keeps its default text (FM4's scenes have none)"]
            bad = sorted({f.decode() for _, f, _ in nodes if font_map(f) != f})
            if bad:
                return [f"fonts FM4 has no name for: {', '.join(bad)}"]
        elif low.endswith(".bgf"):
            bgf_fonts(data)                          # walks the string pool; raises when it does not add up
    except DashError as e:
        return [str(e)]
    return []


# ----------------------------------------------------------------------------------------------
# needle rotation tracks in a .bgf (the NSX's dial on the borrowed Lexus LFA scene)
#
# A needle's sweep is a keyframe track on its pivot node [V: the LFA's dash_lex_lfa_10.bgf, Gauge_Tach and
# Gauge_Tach_Memory]: u32 node id, u8 2, the property bytes ROTATION_PROP, u8 0, u16 key count, then per key
# u32 time, f32 value, f32 0, f32 handle, f32 0, f32 handle (radians, big-endian).  The handles lie at a third
# and two thirds of the way to the next key's value on every key of the LFA's tracks (straight segments),
# so they are read as the Bezier controls of the segment that starts at the key [I]; the last key's are -1
# degree (unused).  The LFA: 12 keys, times 0..1050 (the PROGRESS slide's length; the LFA's FM4 torque curve
# ends at 10,500 rpm, so time = rpm / 10 [I: the contract's progress taken as rpm / that end]), values 0 to
# -255 degrees (0 points the needle down, negative turns it clockwise on screen: the face's 4 at -60, 5 at
# -90, 8 at -180 degrees, as its keys say).
ROTATION_PROP = b"\x3b\xee\x96\x01"
ROTATION_TRACK = re.compile(rb"(?s)(.{4})\x02" + re.escape(ROTATION_PROP) + rb"\x00(.{2})")


def rotation_tracks(bgf):
    """[(offset of the first key, node id, [(time, value, handle1, handle2)])] of every rotation track."""
    out = []
    for m in ROTATION_TRACK.finditer(bgf):
        node = struct.unpack(">I", m.group(1))[0]
        n = struct.unpack(">H", m.group(2))[0]
        o = m.end()
        if not 2 <= n <= 256 or o + 24 * n > len(bgf):
            continue
        keys = []
        for k in range(n):
            t, v, z1, h1, z2, h2 = struct.unpack_from(">I5f", bgf, o + 24 * k)
            if z1 != 0.0 or z2 != 0.0:
                raise DashError(f"rotation track at {m.start():#x}: key {k} has non-zero padding")
            keys.append((t, v, h1, h2))
        if any(b[0] <= a[0] for a, b in zip(keys, keys[1:])):
            raise DashError(f"rotation track at {m.start():#x}: key times do not rise")
        out.append((o, node, keys))
    return out


def set_rotation_sweep(bgf, sweep_rad, expect_end=None):
    """The .bgf with every rotation track rewritten as one straight sweep: value = sweep x time / last time
    (the last key at the full sweep), each segment's handles at a third and two thirds; times and the last
    key's handles kept.  expect_end: the last key time every track must have (else DashError)."""
    out = bytearray(bgf)
    tracks = rotation_tracks(bgf)
    if not tracks:
        raise DashError("no rotation track in the scene")
    for o, node, keys in tracks:
        end = keys[-1][0]
        if expect_end is not None and end != expect_end:
            raise DashError(f"rotation track of node {node} ends at {end}, not {expect_end}")
        vals = [sweep_rad * t / end for t, _, _, _ in keys]
        for k, v in enumerate(vals):
            struct.pack_into(">f", out, o + 24 * k + 4, v)
            if k + 1 < len(vals):
                d = vals[k + 1] - v
                struct.pack_into(">f", out, o + 24 * k + 12, v + d / 3)
                struct.pack_into(">f", out, o + 24 * k + 20, v + 2 * d / 3)
    return bytes(out)


# ----------------------------------------------------------------------------------------------
# self-test

def disc_scenes(root):
    """{media (lower case): (name, {'.fbf'|'.bgf'|'.bsg': bytes})} of a disc tree's media\\cars\\<car>.zip."""
    from fzip import FZip
    out = {}
    cars = Path(root) / "media" / "cars"
    for zp in sorted(cars.glob("*.zip")) if cars.is_dir() else []:
        z = FZip(zp)
        want = f"digitalgauge/dash_{zp.stem.lower()}"
        found = {}
        for info in z.infos([want + ".*"]):
            ext = info.filename.lower()[len(want):]
            if ext in (".fbf", ".bgf", ".bsg"):
                found[ext] = z.read(info)
        z.close()
        if ".fbf" in found:
            out[zp.stem.lower()] = (zp.stem, found)
    return out


def pack_scenes(root):
    """The same for the cars of extracted content packages: <pkg>\\Media\\DLCZips\\<offer>_pri_65.zip with
    media/cars/<car>/digitalgauge/dash_<car>.*; a car several packs ship counts once (lowest offer)."""
    from fzip import FZip
    zips = []
    for zp in Path(root).glob("*/Media/DLCZips/*_pri_65.zip"):
        tag = zp.stem.split("_pri_")[0]
        if tag.isdigit():
            zips.append((int(tag), zp))
    return zip_scenes(FZip(zp) for _, zp in sorted(zips))


def fm4_pack_scenes(disc2, downloads):
    """The same for FM4's car packages (disc 2 and the downloads, STFS read in place, fm4packs.py)."""
    import re as _re
    import stfs
    from fm4packs import packages
    from fzip import FZip

    def mains():
        for pk in packages(disc2, downloads):
            try:
                s = stfs.Stfs(pk)
            except ValueError:
                continue
            for i, e in enumerate(s.entries):
                if not e["dir"] and _re.search(r"DLCZips/\w+_pri_65\.zip$", s.path_of(i), _re.I):
                    yield FZip(s.open_entry(i))
            s.f.close()
    return zip_scenes(mains())


def zip_scenes(zips):
    out = {}
    for z in zips:
        found = {}
        for info in z.infos(["media/cars/*/digitalgauge/dash_*"]):
            parts = info.filename.split("/")
            if len(parts) != 5 or parts[4].lower().rsplit(".", 1)[0] != f"dash_{parts[2].lower()}":
                continue
            ext = "." + parts[4].lower().rsplit(".", 1)[1]
            if ext in (".fbf", ".bgf", ".bsg"):
                found.setdefault(parts[2], {})[ext] = z.read(info)
        z.close()
        for name, sc in found.items():
            if ".fbf" in sc:
                out.setdefault(name.lower(), (name, sc))
    return out


def fonts_blind(data):
    """`data` with every font name replaced by a placeholder (to tell font-only differences apart)."""
    if data[:4] in (struct.pack(">I", REV_HORIZON), struct.pack(">I", REV_FM4)):
        data = struct.pack(">I", REV_FM4) + data[4:]
    return FONT_STR.sub(b"\x00\x00\x00\x02dg", data)


def selftest(args):
    """Convert every Horizon / Horizon 2 dash scene; compare with FM4's own scene of the same car."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    problems = []
    hz = disc_scenes(args.hz_root)
    hz_dlc = pack_scenes(args.hz_dlc)
    fh2 = disc_scenes(args.fh2_root)
    fm4 = disc_scenes(args.fm4_root)
    fm4_dlc = fm4_pack_scenes(args.fm4_disc2, args.fm4_downloads)
    print(f"  dash scenes: Horizon disc {len(hz)}, Horizon downloads {len(hz_dlc)}, Horizon 2 disc {len(fh2)}; "
          f"FM4 disc {len(fm4)}, FM4 car packs {len(fm4_dlc)}")
    for media, sc in fm4_dlc.items():
        fm4.setdefault(media, sc)
    for media, sc in hz_dlc.items():                 # a download car that is also on Horizon's disc: the disc's
        hz.setdefault(media, sc)
    stats = {"fbf": 0, "nodes": 0, "bgf": 0, "renamed": 0}
    done = []                                        # (game, media, name, scene, fbf, bgf) per donor game
    for label, scenes in (("Horizon", hz), ("Horizon 2", fh2)):
        for media, (name, sc) in sorted(scenes.items()):
            try:
                fbf, nodes = fbf_down(sc[".fbf"])
                bgf, ren = bgf_fonts(sc[".bgf"]) if ".bgf" in sc else (None, 0)
            except DashError as e:
                problems.append(f"{label} {name}: {e}")
                continue
            stats["fbf"] += 1
            stats["nodes"] += nodes
            stats["bgf"] += bgf is not None
            stats["renamed"] += ren
            done.append((label, media, name, sc, fbf, bgf))
    print(f"  converted {stats['fbf']} .fbf ({stats['nodes']} text nodes) and {stats['bgf']} .bgf "
          f"({stats['renamed']} font names renamed); no Horizon font name left in any")
    pairs = exact = bgf_exact = bsg_same = 0
    others, font_pairs = [], {}
    for label, media, name, sc, fbf, bgf in done:
        if media not in fm4:
            continue
        theirs = fm4[media][1]
        pairs += 1
        ref = theirs[".fbf"]
        if fbf == ref:
            exact += 1
            why = None
        elif fonts_blind(fbf) == fonts_blind(ref):
            why = "font names only"
        elif len(fbf) == len(ref):
            why = f"design (same size, {sum(a != b for a, b in zip(fbf, ref))} bytes differ)"
        else:
            why = f"design ({len(fbf)} vs FM4's {len(ref)} bytes)"
        if bgf is not None and theirs.get(".bgf") == bgf:
            bgf_exact += 1
        if sc.get(".bsg") is not None and sc.get(".bsg") == theirs.get(".bsg"):
            bsg_same += 1
        if why in (None, "font names only"):
            # the same design in both games: which FM4 font stands where the donor names a Horizon font
            for (_, a), (_, b) in zip(font_names(sc[".fbf"]), font_names(ref)):
                if a not in FM4_FONTS.values() and a not in FM4_OTHER_FONTS:
                    font_pairs[(a.decode(), b.decode())] = font_pairs.get((a.decode(), b.decode()), 0) + 1
        if why:
            others.append(f"{name} ({label}): .fbf differs from FM4's: {why}")
        elif args.list:
            print(f"  {name} ({label}): .fbf = FM4's")
    print(f"  cars with a dash in both games: {pairs}; converted .fbf byte-identical to FM4's: {exact}; "
          f".bgf identical after the font rename: {bgf_exact}; .bsg identical: {bsg_same}")
    for o in others:
        print("  " + o)
    print("  where the same design names a Horizon font, FM4's scene has: " +
          ", ".join(f"{a} -> {b} {n}x" for (a, b), n in sorted(font_pairs.items())))
    if exact < args.expect_exact:
        problems.append(f"only {exact} of {pairs} converted .fbf equal FM4's (expected at least {args.expect_exact})")
    if getattr(args, "fm3_root", None):
        problems += selftest_fm3(args.fm3_root, args.fm4_root, fm4, args.list)
    for p in problems:
        print("PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


def selftest_fm3(fm3_root, fm4_root, fm4, show=False):
    """Convert every FM3 dash scene under fm3_root (fbf_from_fm3; the .bgf string pool walked); for the cars
    FM4 also has with a dash, compare with FM4's own bytes.  A pair that differs only in its texture paths
    is a problem (FM4's rule for them is fbf_from_fm3's); other differences are designs FM4 changed.
    Returns [problems]."""
    srcs = fm3_scene_sources(fm3_root)
    if not srcs:
        print(f"  FM3: no dash scenes under {fm3_root}, skipped")
        return []
    shared = fm4_shared_names(fm4_root)
    problems, fonts, done = [], [], 0
    pairs = exact = paths = bgf_same = 0
    for dash, sc in sorted(srcs.items()):
        media = dash[len("dash_"):]
        try:
            fbf, _, placed = fbf_from_fm3(read_source(sc[".fbf"]), media, shared)
            bgf = read_source(sc[".bgf"]) if ".bgf" in sc else None
            if bgf is not None:
                bgf_fonts(bgf)
        except DashError as e:
            if "not recognised" in str(e) or "not one of FM4's" in str(e):
                fonts.append(f"{media} ({e})")
                continue
            problems.append(f"FM3 {media}: {e}")
            continue
        done += 1
        if media not in fm4:
            continue
        theirs = fm4[media][1]
        pairs += 1
        bgf_same += bgf is not None and bgf == theirs.get(".bgf")
        if fbf == theirs[".fbf"]:
            exact += 1
            if show:
                print(f"  {media} (FM3): .fbf = FM4's")
        elif ANY_TEXTURE_STR.sub(b"<T>", fbf) == ANY_TEXTURE_STR.sub(b"<T>", theirs[".fbf"]):
            # the same design; FM4 names some textures Shared.zip has from a copy in the car's folder instead
            # (both forms are in FM4's own scenes): the texture names must agree
            ours = [m.group().rsplit(b"\\", 1)[1] for m in ANY_TEXTURE_STR.finditer(fbf)]
            ref = [m.group().rsplit(b"\\", 1)[1] for m in ANY_TEXTURE_STR.finditer(theirs[".fbf"])]
            paths += 1
            if ours != ref:
                problems.append(f"FM3 {media}: other textures than FM4's in the same design")
    print(f"  FM3: converted {done} of {len(srcs)} dash scenes ({len(fonts)} left out for a font FM4 lacks: "
          f"{', '.join(fonts) or '-'}); cars with a dash in both games: {pairs}; .fbf byte-identical to FM4's: "
          f"{exact}, the same but FM4 copied a shared texture into the car: {paths}, other designs: "
          f"{pairs - exact - paths}; .bgf identical: "
          f"{bgf_same}")
    if pairs >= FM3_PAIRS_ALL and exact < FM3_EXPECT_EXACT:
        problems.append(f"FM3: only {exact} of {pairs} converted .fbf equal FM4's (expected {FM3_EXPECT_EXACT})")
    return problems


def info(args):
    data = Path(args.file).read_bytes()
    if data.startswith(BGF_MAGIC):
        size = struct.unpack_from(">I", data, BGF_POOL_SIZE_AT)[0]
        print(f".bgf, string pool {size:#x} bytes; fonts: {sorted({f.decode() for _, f in font_names(data)})}")
        return 0
    rev = revision(data)
    nodes = text_nodes(data, rev)
    print(f".fbf revision {rev:#x}, {len(nodes)} text nodes")
    for m, font, fend in nodes:
        extra = ""
        if rev == REV_HORIZON:
            extra = f", float {struct.unpack_from('>f', data, fend + NODE_TAIL + 1)[0]:g}"
        print(f"  {m.start():#07x} default {m.group(2)!r} font {font.decode()!r}{extra}")
    return 0


def main():
    here = Path(__file__).resolve().parent
    data = here.parents[1] / "data"
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for kind in ("fbf", "bgf"):
        p = sub.add_parser(kind)
        p.add_argument("src")
        p.add_argument("dst")
    p = sub.add_parser("info")
    p.add_argument("file")
    s = sub.add_parser("selftest")
    s.add_argument("--hz-root", default=str(data / "horizon" / "disc"))
    s.add_argument("--hz-dlc", default=str(data / "horizon" / "dlc"), help="Horizon's extracted download packs")
    s.add_argument("--fh2-root", default=str(data / "fh2" / "disc"))
    s.add_argument("--fm4-root", default=str(data / "extracted" / "disc1"))
    s.add_argument("--fm4-disc2", default=str(data / "extracted" / "disc2" / "content" / "0000000000000000" /
                                              "4d530910" / "00000002"), help="FM4 disc 2 packages (STFS)")
    s.add_argument("--fm4-downloads", default=str(data / "dlc"), help="FM4's downloaded packages (STFS)")
    s.add_argument("--expect-exact", type=int, default=EXPECT_EXACT,
                   help=f"minimum count of converted .fbf equal to FM4's (default {EXPECT_EXACT})")
    s.add_argument("--list", action="store_true", help="also list the pairs that match")
    s.add_argument("--fm3-root", default=str(data / "fm3"), help="Forza Motorsport 3 extraction (its dash scenes)")
    s.add_argument("--fm3-only", action="store_true", help="only the FM3 scenes")
    args = ap.parse_args()
    if args.cmd == "selftest" and args.fm3_only:
        fm4 = disc_scenes(args.fm4_root)
        for media, sc in fm4_pack_scenes(args.fm4_disc2, args.fm4_downloads).items():
            fm4.setdefault(media, sc)
        problems = selftest_fm3(args.fm3_root, args.fm4_root, fm4, args.list)
        for p in problems:
            print("PROBLEM " + p)
        print("OK" if not problems else f"{len(problems)} problem(s)")
        return 1 if problems else 0
    if args.cmd == "selftest":
        return selftest(args)
    if args.cmd == "info":
        return info(args)
    src = Path(args.src).read_bytes()
    out, n = fbf_down(src) if args.cmd == "fbf" else bgf_fonts(src)
    Path(args.dst).write_bytes(out)
    print(f"{args.dst}: {n} {'text nodes' if args.cmd == 'fbf' else 'font names renamed'}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except DashError as e:
        sys.exit(f"hzdash: {e}")
