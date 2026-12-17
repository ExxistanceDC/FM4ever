#!/usr/bin/env python3
"""The make logos FM4 draws on a white card (Mitsubishi, Porsche, Wiesmann), made like the other makes' from the
player's own textures: the card taken out, the dark lettering turned white, FM4's soft shadow on the big one.

    python makelogos.py build <out.zip> [--fm4-store <00000002 folder>] [--fm4-dlc DIR]
                                         the logos zip from this PC's files (logos whose source isn't the known one
                                         are left out, so FM4's own stay)
    python makelogos.py check [--fm4-store ...] [--pure] [--png-dir DIR]
                                         every logo made again (the C, and with --pure the Python too) and compared
                                         with the recorded results; --png-dir: also with PNGs of the expected pictures
    python makelogos.py export <dir> [--fm4-store ...]
                                         the results as PNGs, for a look
    python makelogos.py selftest [rounds] [--sources]
                                         the C (setup\\native\\fm4logos.c) against this Python on made-up images and
                                         textures; --sources: the real sources too, when this PC has them (C only)

The recipe, applied to a logo's top image level (decoded from its .xds):
  1. colour to alpha against white, inside the card: the card is the box of the pixels with alpha above 250 (its
     drop shadow, outside that box, goes); a channel of 247 or more counts as white; per pixel a2 = the largest
     (255 - c) / 255, the colour (c - 255 (1 - a2)) / a2, the alpha alpha * a2 (in doubles, rounded half to even);
  2. the card's 2-pixel anti-aliased edge cleared (alpha 0 on the box's outer two rows and columns);
  3. white slots (_LG, _I, _SM): a pixel that is dark (luminance below 140) and colourless (spread below 48) turns
     white, unless it lies in the coloured emblem's own box (pixels with spread above 60 and alpha above 128, grown by
     2): the wordmarks, Wiesmann's script; the diamonds and Porsche's crest keep their colours and black lines;
  4. the big one (_LG): FM4's drop shadow, by the make builder's own routine (hzmakes.Image.shadowed).
Then encoded into a template (the source itself; Wiesmann's: the disc's copy of the same size and format with one
level, as every other FM4 make logo - the title update's carry a mip chain; on a Rev 1 disc, whose Wiesmann is the
update's, the disc's Mitsubishi of the same slot, which gives the same bytes).

The same zip carries the upgrade shop's maker logos FM4 lists but has no picture for (PART_LOGOS: Edo Competition,
Hennessey), from the donor game's own copy (Forza Motorsport 3 / Forza Horizon / Forza Horizon 2, whichever this PC
has, as the converters' staging puts them): steps 1 and 2 of the recipe, then the logo moved to the middle of FM4's
tile size (part_py), encoded into FM4's own logo of that slot. A names-only refresh stages no donor game, so the copy
in the strings pack installed before is kept when it is one of the recorded results.

The sources are checked before use and the results after, each by its SHA-256 or, when the bytes differ, by the
SHA-256 of its decoded pixels (pixels_sha256: the top level, alpha included), so another edition's copy of the same
art is taken wherever the install has it (Wiesmann: the title update's media.zip, or a Rev 1 disc's own Textures.zip,
which carries the update's files). A logo whose source is another picture (another design, an edited file) or whose
result differs is left out with a log line, and FM4's own logo stays. Nothing of FM4's pixels ships: the recipe runs
on the player's PC.

The shared strings pack (hzstrings.py) carries the result as its own zip ZIP_NAME, mounted at game:\\ (not named in
zipmount.xml) at a priority above the title update's 100000, so it is found before every original (the disc's 80,
the Porsche pack's 65, the title update's media.zip 100000).

The recipe has a C twin (setup\\native\\fm4logos.c in the fm4native library, bound here through ctypes); this Python
stays the reference and the fallback, and both give the same bytes. FM4_LOGOS_PURE=1 skips the C. Stdlib only.
"""
import argparse
import hashlib
import os
import random
import sys
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import hzmakes                                    # noqa: E402
import xds                                        # noqa: E402

ROOT = HERE.parents[1]
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
# Not named in the pack's zipmount.xml, so the game mounts it at game:\ (as a pack's main zip); priority above the
# title update's media.zip (100000, the highest of FM4's own mounts): the game's mount list is sorted by priority,
# highest first, and the first mount holding a path wins.
ZIP_NAME = "MakeLogos_pri_100412.zip"
PRIORITY = 100412
NATIVE_VERSION = 2
# The recipe's revision: raised in a commit that changes what it makes (with the result hashes below), so FM4ever
# Setup offers the shared strings pack's update (hzstrings.STRINGS_REV).
REV = 1

WHITEN, SHADOW = 1, 2
FLAGS = {"Manufacturer_Logos_LG": WHITEN | SHADOW, "Manufacturer_Logos_I": WHITEN, "Manufacturer_Logos_SM": WHITEN,
         "Manufacturer_Logos": 0}
# FM4's Porsche Expansion (offer 34): its L_MAN_POR logos are the ones FM4 shows for Porsche (the disc's
# L_MAN_Porsche_Logo is another design, not shown)
PORSCHE_PACK = "E3470A83732B9093D220BF7D6506FB30517900064D"
PORSCHE_ZIP = "34_pri_65.zip"
# the shared strings pack (hzstrings.py), where an installed copy of this zip is
STRINGS_PACK = "4d5309104800ffff"


def _ci(root, *names):
    """root / names, each name matched whatever its case (a case-sensitive file system); None when missing."""
    p = Path(root)
    for n in names:
        if not p.is_dir():
            return None
        hit = p / n
        if not hit.exists():
            hit = next((c for c in p.iterdir() if c.name.lower() == n.lower()), None)
            if hit is None:
                return None
        p = hit
    return p

# (make, logo base name, slot, places, SHA-256 of the source, SHA-256 of its pixels (pixels_sha256), templates, SHA-256
# of the result, SHA-256 of its pixels). Places: where the source may be, in order; the first that holds the known
# picture is taken, by its bytes or, another edition's or packing's copy, by its decoded pixels: ("disc", member of
# the game's media\UI\Textures.zip), ("porsche", member of the Porsche pack's main zip), ("tu", member of the title
# update's media.zip). Templates: None, the source itself; or ((place, SHA-256), ...): the first known one, else the
# first there (the result is checked either way). A result is taken when its bytes or its pixels are the recorded
# ones.
#
# Wiesmann: the title update's design. A US, Japanese or European / Australian disc has it in the title update's
# media.zip (the European final update's is the same file); a Rev 1 disc (US or Europe, the Essentials Edition: the
# update built in, no update installed) in its own Textures.zip, at the disc's path. The template
# is a one-level texture of the slot: the original disc's Wiesmann, or on Rev 1 (its Wiesmann is the update's, with a
# mip chain) the disc's Mitsubishi of the same slot: the same header and the same bytes outside the picture, so the
# same result to the byte.
_WIESMANN_TEMPLATE_SHA = {
    "Manufacturer_Logos_LG": ("825b6413ebd34e03c926008cc7d99e7c81610b80fe66a8d331f316891a839ef5",
                              "8e0851a638971ffba9cd48b150b0ff9176c555ce87148fd5de2563447bd9e22b"),
    "Manufacturer_Logos_I": ("82f1967a815c48b8ed6b0d73abb3c1bfa6490aa552f47dfe949e4c82187d2c16",
                             "580b053e9a1991f1d5dd4328f59c9d8f000fa3eae39188df9c16105e7dd7f44a"),
    "Manufacturer_Logos_SM": ("2ae0ad7abbf5d15b0f30c05945b67582c12c47a4a9c24229ecd47d93f766cafb",
                              "af4f88a3555c376e85e2babf4f35f8cd9333dd8210ed2e7b6a63c20f04ba0775"),
}


def _wiesmann_places(slot):
    return (("tu", f"ui/textures/ui4/logos/{slot.lower()}/l_man_wiesmann_logo.xds"),
            ("disc", f"UI4/Logos/{slot}/L_MAN_Wiesmann_Logo.xds"))


def _wiesmann_templates(slot):
    own, mitsubishi = _WIESMANN_TEMPLATE_SHA[slot]
    return ((("disc", f"UI4/Logos/{slot}/L_MAN_Wiesmann_Logo.xds"), own),
            (("disc", f"UI4/Logos/{slot}/L_MAN_Mitsubishi_Logo.xds"), mitsubishi))


LOGOS = (
    ("Mitsubishi", "Mitsubishi", "Manufacturer_Logos_LG",
     (("disc", "UI4/Logos/Manufacturer_Logos_LG/L_MAN_Mitsubishi_Logo.xds"),),
     "8e0851a638971ffba9cd48b150b0ff9176c555ce87148fd5de2563447bd9e22b",
     "efc617299fde0fd50c6d2564af1e1cf0edac18ae40229b0825cbef651c72357c", None,
     "67a7b4b1396a1e2e9dedd434d95765801f5985ab12ffe8fbfb56d0a2bf39b7fa",
     "a24283214bafb21c28989078e62f3e070cb3111351a4aca9bfd4e1629b4fcade"),
    ("Mitsubishi", "Mitsubishi", "Manufacturer_Logos_I",
     (("disc", "UI4/Logos/Manufacturer_Logos_I/L_MAN_Mitsubishi_Logo.xds"),),
     "580b053e9a1991f1d5dd4328f59c9d8f000fa3eae39188df9c16105e7dd7f44a",
     "f69d7cbdf93ac1868bcf12f1a749971f7992dc0ddd99b6e9d04b04cc726b9193", None,
     "c2f9b1e8024a5e01a0c91a0e361f9162a3b1e9bfa7cdf356053f039564c58d43",
     "fd79e2225c2f306a51045de0fe0bd6574132f70a456f8c3e39109d77ca71f15d"),
    ("Mitsubishi", "Mitsubishi", "Manufacturer_Logos_SM",
     (("disc", "UI4/Logos/Manufacturer_Logos_SM/L_MAN_Mitsubishi_Logo.xds"),),
     "af4f88a3555c376e85e2babf4f35f8cd9333dd8210ed2e7b6a63c20f04ba0775",
     "e661dda3c16a0a873b172bac8d1f1140fd3b1be724993f3d25dcb53b75d937f4", None,
     "40c81e7d96f7569f78fa14e93004dc5739865921277b0b65052c5064d6492f80",
     "c2c85ee262745770e581d61e833e07995d60f11a95974cef810a24844a52d14c"),
    # the dealership's grid tile (colour design): its card goes too, the lettering stays black
    ("Mitsubishi", "Mitsubishi", "Manufacturer_Logos",
     (("disc", "UI4/Logos/Manufacturer_Logos/L_MAN_Mitsubishi_Logo.xds"),),
     "3872d648e721da0dbaa7ec4fabe8907345a87e6fd94b0f99da5f581cb0105dc0",
     "efc84694faa60337bc4e0abb008dfb29fc7bb75b8fc52df585ab74c1fa245b4f", None,
     "2b281983e9b9b6ec581dd66cb10b99629c3d223c53b2a76d50a77c72e141a672",
     "c7d81951bbd09bf07f831d95429dc78926760d5e9a6a6dd34e2666d84236e927"),
    ("Porsche", "POR", "Manufacturer_Logos_LG",
     (("porsche", "media/UI/Textures/UI4/Logos/Manufacturer_Logos_LG/L_MAN_POR_Logo.xds"),),
     "b01987572c3b1c10c040d160dca04ce246ca3b75bf04526f4fde4b1d69cd1500",
     "788c3815dab279aab2cb63dd51761bfddc1fa1b1f9c30cda86ff87696e7c3925", None,
     "f056565a8d7af54fe83ca17de5885bba3263577db11b5058063790277a1d521b",
     "710a5e447ee001699eb247fb6cb8185bf059cbbe3e2908ff296ed9c006b43cfb"),
    ("Porsche", "POR", "Manufacturer_Logos_I",
     (("porsche", "media/UI/Textures/UI4/Logos/Manufacturer_Logos_I/L_MAN_POR_Logo.xds"),),
     "b2db38a961a42200376a22dc023475815d932679826b119d6ff05c65d6d5dd6d",
     "d5f12c1420cf45f6e3e2831c371de99b9a005e882b7cfceb0a45213ef567b75b", None,
     "40464e5612c756a6f3aedc9b2ed8cb35138efaf23c2001904232b98d60ea5205",
     "8f5c349a2adab7f7e33e66b93be4a1f5f2dd1722565e6aa387d35a49f49c9fbe"),
    ("Porsche", "POR", "Manufacturer_Logos_SM",
     (("porsche", "media/UI/Textures/UI4/Logos/Manufacturer_Logos_SM/L_MAN_POR_Logo.xds"),),
     "346e6e9db05ac18a56538a3fc8fc6d92e07a4aaee9f4e512421121909c5dd1d2",
     "a390da27ae32670695f74503a6c785a390eaf1d86218b6dbb30a5c85e4863fe9", None,
     "de786aa1ef9921eb8d393c5d5626f957b14c824643f208da4ad5e723f08fdcc0",
     "62b8d4a4a4b636a10ebd91119e6e54081837fbe789962cdf25d8e8b7d983e7c0"),
    ("Wiesmann", "Wiesmann", "Manufacturer_Logos_LG", _wiesmann_places("Manufacturer_Logos_LG"),
     "b01f520d205634d10104e9b191922c94cdc82662259c07312ea9b55f4f5a80a0",
     "c5cdee0ac6976d5f498d0e2abe3fad3e388920c2734baa3c7560c53255758188",
     _wiesmann_templates("Manufacturer_Logos_LG"),
     "ad55f9bbdf6990dbb373c989fb71ec52ce483f01344b74fbac7901f7b5030ad7",
     "3f05b9e41b581a9516a25ad633601eb3640687e079c80b33f1db1aba547b56e8"),
    ("Wiesmann", "Wiesmann", "Manufacturer_Logos_I", _wiesmann_places("Manufacturer_Logos_I"),
     "6f300a591860437c9e14db32ae80ee634c4d8ba6bcff3b4cd6cff6d5ddb02290",
     "c000dd631f62b35adfc2ae70351a2031717af4e0ed28a336f2ba60d763549ddc",
     _wiesmann_templates("Manufacturer_Logos_I"),
     "ab614609b218ffb3abd2c44e314d46a6f6a5a393f286648493de33bd69df3511",
     "46010e557451b8e87480e6fa3c2607ced3a6fe04fa1c2e59d024c5e59e693557"),
    ("Wiesmann", "Wiesmann", "Manufacturer_Logos_SM", _wiesmann_places("Manufacturer_Logos_SM"),
     "1555ff2abeca31c971111e7c3422d73f7befd37648b527e554d0c3288065684d",
     "6aa8c9cfaa0ee4697a5344a8ca13309d69ac82cc2818b5cdd4ae6699275793ad",
     _wiesmann_templates("Manufacturer_Logos_SM"),
     "2966ae9c8779417035e5ae00224196d3667ad36abfa9ab0ff38b4f6378882bea",
     "7fab2e295a28929993c76deaa7cfcb7de9f2c10496cc99a9d83ea0c3235449fd"),
)


def zip_path(base, slot):
    """The logo's path in the zip (game:\\ + this; FM4's own path, the case as the Porsche pack writes it)."""
    return f"media/UI/Textures/UI4/Logos/{slot}/L_MAN_{base}_Logo.xds"


# The upgrade shop's maker logos FM4 lists in List_PartManufacturer but ships no picture for (an empty tile): taken from
# the donor game's own copy, a logo on white (Forza Motorsport 3, Forza Horizon, Forza Horizon 2 ship the same art),
# through part_py: colour to alpha, the edge cleared, moved to the middle of FM4's tile size. Templates: FM4's own logos
# of the same slot and size (the disc's decal081, FM4's 220 x 123 big tiles; decal146, a 132 x 68 small one).
# (maker, LogoPath, slot, sources [(game, member of its media\UI\Textures.zip, SHA-256, SHA-256 of the result: FM3's
# copies decode to other pixels than the Horizons', SHA-256 of its pixels: another edition's copy of the same art
# is taken too)] in order of preference, template, its SHA-256).
PART_LOGOS = (
    ("Edo Competition", "decal122", "Car_Parts_Logos",
     (("fm3", "UI4/Logos/Car_Parts_Logos/decal122.xds",
       "b7f045b2123e9e751418aa7f85c2cd55d7687b59701c58e3f295b9b3a3d2e64f",
       "7f0bafd902945e90884beed7935c8efc4331b7c3b757df11334ffcadd6b4a4ef",
       "4e5dc26a97e3a555bea058b136bfbe092d04434b0f905ecac463389293569246"),
      ("fh1", "UI4/Logos/Car_Parts_Logos/decal122.xds",
       "3d5dd6f4d52eb1f3f4b15c13edf47de7044e8f0cc3c7c059eee1b0276bdbddef",
       "20638ef0ea34f6b08824391b02b9852b82d332e13d4c1e2461c681b34437c785",
       "b58b3afdcc19f37b3593d4d85d34980b8917994690f2418f48f262af7c9a78f8"),
      ("fh2", "UI4/Logos/Car_Parts_Logos/decal122.xds",
       "3d5dd6f4d52eb1f3f4b15c13edf47de7044e8f0cc3c7c059eee1b0276bdbddef",
       "20638ef0ea34f6b08824391b02b9852b82d332e13d4c1e2461c681b34437c785",
       "b58b3afdcc19f37b3593d4d85d34980b8917994690f2418f48f262af7c9a78f8")),
     ("disc", "UI4/Logos/Car_Parts_Logos/decal081.xds"),
     "2b80bb31c14e9652796e27e7ac52275c0d53188948ceb027156699cdef82ce0d"),
    ("Edo Competition", "decal122", "Car_Parts_Logos_SM",
     (("fm3", "UI4/Logos/Car_Parts_Logos_SM/decal122.xds",
       "fdf3945e77416eacd8e827ed125ff1e9a4f5e0e47ae24a4823ac458698945b0c",
       "3294ba32e13ca23ef3fc225b5de9a2da7a98ff7a220ede258a6c37b1ecb10894",
       "5cbcdab593492a1af1e98b2e28968d6da7daa61ef68f0972a0845d6f1c364231"),
      ("fh1", "UI4/Logos/Car_Parts_Logos_SM/decal122.xds",
       "24845811124657227dde5b92165141c9a8862c380386be99acca28304fdb5c6d",
       "2b9ca330a72dbc4048f98c156837d6de9713295fc85dd3862b5b9dce105ef723",
       "cc60b8e2ae7f0dc9a9a2f2195e4ebdb50957f735bc5cf9e13d4c6366d7d7b101"),
      ("fh2", "UI4/Logos/Car_Parts_Logos_SM/decal122.xds",
       "24845811124657227dde5b92165141c9a8862c380386be99acca28304fdb5c6d",
       "2b9ca330a72dbc4048f98c156837d6de9713295fc85dd3862b5b9dce105ef723",
       "cc60b8e2ae7f0dc9a9a2f2195e4ebdb50957f735bc5cf9e13d4c6366d7d7b101")),
     ("disc", "UI4/Logos/Car_Parts_Logos_SM/decal146.xds"),
     "e4d137bd982d50b4d913df22597c7080e7c10b8559d5c4bef06c31192b2c0bb9"),
    ("Hennessey", "decal176", "Car_Parts_Logos",
     (("fh2", "UI4/Logos/Car_Parts_Logos/decal176.xds",
       "4f05a715a7d1c1d065f8c3d6b1b4b3fbb8dff8c7cbeecc14dd44d683ad7edc98",
       "ff60cfe1b3c8713aceeb29a1d6ba9bfc4bc0e314ca730d79f0b9b089a6bb7b8b",
       "b5125c004601a79e0c253ad2599abc16749d3961b8357f97ba69ee37b1d6bf3d"),
      ("fh1", "UI4/Logos/Car_Parts_Logos/decal176.xds",
       "4f05a715a7d1c1d065f8c3d6b1b4b3fbb8dff8c7cbeecc14dd44d683ad7edc98",
       "ff60cfe1b3c8713aceeb29a1d6ba9bfc4bc0e314ca730d79f0b9b089a6bb7b8b",
       "b5125c004601a79e0c253ad2599abc16749d3961b8357f97ba69ee37b1d6bf3d"),
      ("fm3", "UI4/Logos/Car_Parts_Logos/decal176.xds",
       "275fe12aa42565545245c1606d0f4a800a28f1bd4c4e500715dfd1da9b1d90e1",
       "e65640a3ed2f194466be59def93e25e2778b224c8ffe311b067f892eb824483e",
       "da0c5bdd504ca88670377a3e2fbd2ff69ea6c28b6289a0e9bd8759a6d2ba423a")),
     ("disc", "UI4/Logos/Car_Parts_Logos/decal081.xds"),
     "2b80bb31c14e9652796e27e7ac52275c0d53188948ceb027156699cdef82ce0d"),
    ("Hennessey", "decal176", "Car_Parts_Logos_SM",
     (("fh2", "UI4/Logos/Car_Parts_Logos_SM/decal176.xds",
       "9756d232da930eb7b17491c3ab99067471f123edc7659aa356a3c6f7b4918cbc",
       "c936c4d0a1aa70d99847c0fcdd6db647ab6d7c524205267bc30f5da4eda0cd1e",
       "9461aae0aba99555c53dce9ed8aeb9cfa2f9304641fadbb133a9758c52c72847"),
      ("fh1", "UI4/Logos/Car_Parts_Logos_SM/decal176.xds",
       "9756d232da930eb7b17491c3ab99067471f123edc7659aa356a3c6f7b4918cbc",
       "c936c4d0a1aa70d99847c0fcdd6db647ab6d7c524205267bc30f5da4eda0cd1e",
       "9461aae0aba99555c53dce9ed8aeb9cfa2f9304641fadbb133a9758c52c72847"),
      ("fm3", "UI4/Logos/Car_Parts_Logos_SM/decal176.xds",
       "e2dc163cad357c89a70826e00a2be569ed8e3d65ca53b952c935211f584b5110",
       "c3146e412bba919cb968f5df3afac971b702a6318a5fb1bb61d30921a11e50a1",
       "70d4edab448a4f43f3ac8b7fb19aee40d4fa846587b4b7a66981044aeb997da3")),
     ("disc", "UI4/Logos/Car_Parts_Logos_SM/decal146.xds"),
     "e4d137bd982d50b4d913df22597c7080e7c10b8559d5c4bef06c31192b2c0bb9"),
)


def part_zip_path(decal, slot):
    """A part maker logo's path in the zip (game:\\ + this; the disc's media\\UI\\Textures.zip path below it)."""
    return f"media/UI/Textures/UI4/Logos/{slot}/{decal}.xds"


# ---------------------------------------------------------------------------------------------------- C binding --

_lib = None


def lib():
    """The bound C library (fm4native's fm4logos), or None."""
    global _lib
    if _lib is None:
        _lib = False
        import fzip
        native = None if os.environ.get("FM4_LOGOS_PURE") else fzip.load_native()
        if native is not None:
            import ctypes as C
            try:
                native.fm4logos_version.restype = C.c_int
                native.fm4logos_version.argtypes = []
                if native.fm4logos_version() == NATIVE_VERSION:
                    p, i, i64 = C.c_char_p, C.c_int, C.c_int64
                    native.fm4logos_recipe.restype = C.c_int
                    native.fm4logos_recipe.argtypes = [p, i, i, i, C.c_void_p]
                    native.fm4logos_decode.restype = C.c_int
                    native.fm4logos_decode.argtypes = [p, i64, C.c_void_p, C.c_void_p, i64]
                    native.fm4logos_encode.restype = i64
                    native.fm4logos_encode.argtypes = [p, i64, p, i, i, C.c_void_p, i64]
                    native.fm4logos_make.restype = i64
                    native.fm4logos_make.argtypes = [p, i64, p, i64, i, C.c_void_p, i64]
                    native.fm4logos_part.restype = i64
                    native.fm4logos_part.argtypes = [p, i64, p, i64, C.c_void_p, i64]
                    _lib = native
            except AttributeError:
                pass
    return _lib or None


def recipe_c(rgba, w, h, flags):
    import ctypes
    out = ctypes.create_string_buffer(w * h * 4)
    if lib().fm4logos_recipe(bytes(rgba), w, h, flags, out) != 0:
        raise RuntimeError("fm4logos_recipe refused its input")
    return out.raw


def decode_c(data):
    """(width, height, RGBA) of an .xds's top level, or None when the C can't read it."""
    import ctypes
    wh = (ctypes.c_int32 * 2)()
    if lib().fm4logos_decode(bytes(data), len(data), wh, None, 0) != 0:
        return None
    out = ctypes.create_string_buffer(wh[0] * wh[1] * 4)
    if lib().fm4logos_decode(bytes(data), len(data), wh, out, len(out)) != 0:
        return None
    return wh[0], wh[1], out.raw


def encode_c(tmpl, w, h, rgba):
    import ctypes
    out = ctypes.create_string_buffer(len(tmpl))
    n = lib().fm4logos_encode(bytes(tmpl), len(tmpl), bytes(rgba), w, h, out, len(out))
    return None if n < 0 else out.raw[:n]


def make_c(src, tmpl, flags):
    import ctypes
    out = ctypes.create_string_buffer(len(tmpl))
    n = lib().fm4logos_make(bytes(src), len(src), bytes(tmpl), len(tmpl), flags, out, len(out))
    if n < 0:
        raise ValueError(f"fm4logos_make refused its input ({n})")
    return out.raw[:n]


# ---------------------------------------------------------------------------------------------------- the recipe --

def card_box(px, w, h, thr=250):
    """(x0, y0, x1, y1), inclusive, of the pixels whose alpha is above `thr`, or None."""
    x0 = y0 = x1 = y1 = None
    for y in range(h):
        row = px[y * w * 4 + 3:(y + 1) * w * 4:4]
        if max(row) <= thr:
            continue
        first = next(x for x in range(w) if row[x] > thr)
        last = next(x for x in range(w - 1, -1, -1) if row[x] > thr)
        x0 = first if x0 is None else min(x0, first)
        x1 = last if x1 is None else max(x1, last)
        y0 = y if y0 is None else y0
        y1 = y
    return None if x0 is None else (x0, y0, x1, y1)


def cut_py(src, w, h):
    """Step 1: colour to alpha against white inside the card's box (RGBA bytes in and out)."""
    box = card_box(src, w, h)
    out = bytearray(w * h * 4)
    for y in range(h):
        inside_row = box is not None and box[1] <= y <= box[3]
        for x in range(w):
            k = (y * w + x) * 4
            a = src[k + 3] / 255.0
            if box is not None and not (inside_row and box[0] <= x <= box[2]):
                a = 0.0
            c = [255.0 if v >= 247 else float(v) for v in src[k:k + 3]]
            a2 = max((255.0 - c[0]) / 255.0, (255.0 - c[1]) / 255.0, (255.0 - c[2]) / 255.0)
            if a2 > 0:
                base = 255.0 * (1.0 - a2)
                rgb = [(v - base) / a2 for v in c]
            else:
                rgb = [0.0, 0.0, 0.0]
            for i in range(3):
                out[k + i] = round(min(max(rgb[i], 0.0), 255.0))
            out[k + 3] = round(min(max(a * a2, 0.0), 1.0) * 255.0)
    return out


def clear_border(px, w, h, box):
    """Step 2: alpha 0 on the box's outer two rows and columns (in place)."""
    if box is None:
        return
    x0, y0, x1, y1 = box
    for y in range(y0, y1 + 1):
        edge_row = y < y0 + 2 or y >= y1 - 1
        for x in range(x0, x1 + 1):
            if edge_row or x < x0 + 2 or x >= x1 - 1:
                px[(y * w + x) * 4 + 3] = 0


def whiten_py(px, w, h):
    """Step 3: dark colourless pixels outside the coloured emblem's box turn white (in place)."""
    ex0 = ey0 = ex1 = ey1 = None
    for y in range(h):
        for x in range(w):
            k = (y * w + x) * 4
            r, g, b, a = px[k:k + 4]
            if max(r, g, b) - min(r, g, b) > 60 and a > 128:
                ex0 = x if ex0 is None else min(ex0, x)
                ex1 = x if ex1 is None else max(ex1, x)
                ey0 = y if ey0 is None else ey0
                ey1 = y
    if ex0 is not None:
        ex0, ey0, ex1, ey1 = max(0, ex0 - 2), max(0, ey0 - 2), min(w - 1, ex1 + 2), min(h - 1, ey1 + 2)
    n = 0
    for y in range(h):
        for x in range(w):
            k = (y * w + x) * 4
            r, g, b, a = px[k:k + 4]
            if a == 0 or max(r, g, b) - min(r, g, b) >= 48 or (r * 299 + g * 587 + b * 114) // 1000 >= 140:
                continue
            if ex0 is not None and ex0 <= x <= ex1 and ey0 <= y <= ey1:
                continue
            px[k] = px[k + 1] = px[k + 2] = 255
            n += 1
    return n


def recipe_py(rgba, w, h, flags):
    """The whole recipe on one image (RGBA bytes of w x h); returns the new RGBA bytes."""
    px = cut_py(rgba, w, h)
    clear_border(px, w, h, card_box(rgba, w, h))
    if flags & WHITEN:
        whiten_py(px, w, h)
    if flags & SHADOW:
        px = hzmakes.Image(w, h, px).shadowed().px
    return bytes(px)


def make_py(src, tmpl, flags):
    """A logo .xds from its source .xds (top level) and its template, in Python."""
    w, h, rgba = xds.Xds(src, "source").decode_rgba()
    out = recipe_py(rgba, w, h, flags)
    return xds.Xds(tmpl, "template").encode_rgba(w, h, out)


def make(src, tmpl, flags, pure=False):
    return make_py(src, tmpl, flags) if pure or lib() is None else make_c(src, tmpl, flags)


def recentre_py(px, w, h, W, H):
    """The box of the pixels with any alpha moved to the middle of a W x H image (the offset rounded down), the rest
    clear; ValueError when there is none or it doesn't fit."""
    box = card_box(px, w, h, 0)
    if box is None:
        raise ValueError("the logo has no pixels")
    x0, y0, x1, y1 = box
    bw, bh = x1 - x0 + 1, y1 - y0 + 1
    if bw > W or bh > H:
        raise ValueError(f"the logo ({bw} x {bh}) is larger than the tile ({W} x {H})")
    out = bytearray(W * H * 4)
    ox, oy = (W - bw) // 2, (H - bh) // 2
    for y in range(bh):
        s = ((y0 + y) * w + x0) * 4
        d = ((oy + y) * W + ox) * 4
        out[d:d + bw * 4] = px[s:s + bw * 4]
    return out


def part_py(src, tmpl):
    """A part maker logo .xds from the donor's (a logo on white, its top level) and FM4's template, in Python: the
    recipe's first two steps (colour to alpha, the edge cleared), moved to the middle of the template's size."""
    w, h, rgba = xds.Xds(src, "source").decode_rgba()
    px = recipe_py(rgba, w, h, 0)
    t = xds.Xds(tmpl, "template")
    W, H = t.fetch.width, t.fetch.height
    return t.encode_rgba(W, H, bytes(recentre_py(px, w, h, W, H)))


def part_c(src, tmpl):
    import ctypes
    out = ctypes.create_string_buffer(len(tmpl))
    n = lib().fm4logos_part(bytes(src), len(src), bytes(tmpl), len(tmpl), out, len(out))
    if n < 0:
        raise ValueError(f"fm4logos_part refused its input ({n})")
    return out.raw[:n]


def part(src, tmpl, pure=False):
    return part_py(src, tmpl) if pure or lib() is None else part_c(src, tmpl)


# -------------------------------------------------------------------------------------------------- the sources --

def sha256(data):
    return hashlib.sha256(data).hexdigest()


def pixels_sha256(data):
    """SHA-256 of what a texture shows: its top level (the level the recipe reads) decoded to RGBA, alpha included,
    after its size as "<w>x<h>\\n"; None when it can't be read. The same with the C decoder or the Python one."""
    got = decode_c(data) if lib() is not None else None
    if got is None:
        try:
            got = xds.Xds(data, "texture").decode_rgba()
        except (ValueError, IndexError, KeyError, TypeError):
            return None
    w, h, rgba = got
    return hashlib.sha256(f"{w}x{h}\n".encode() + bytes(rgba)).hexdigest()


def known(data, sha, px):
    """The bytes are the known file's, or they decode to the known picture (another edition's or another packing's
    copy of the same art)."""
    return sha256(data) == sha or (px is not None and pixels_sha256(data) == px)


def _zip_entry(path, member):
    from fzip import FZip
    z = FZip(path)
    try:
        return z.read(z.find(member))
    finally:
        z.close()


class Sources:
    """Where this PC's copies of the sources are. fm4_root: the game's Disc 1 files (data\\extracted\\disc1; setup's
    staging links it to the installed game); the title update's files: data\\research\\tu_media (setup's staging puts
    its media.zip entries there) or data\\update\\tu00000008\\disc001\\media.zip; the Porsche pack: the content store
    (store: its 00000002 folder), the extracted packs (fm4dlc) or, in the development tree, the test profiles'."""

    def __init__(self, store=None, fm4dlc=None, fm4_root=None, data=None, donors=None):
        data = Path(data) if data else DATA
        game = Path(fm4_root or data / "extracted" / "disc1")
        # whatever its case (a case-sensitive file system: the disc's folder is Media\UI)
        self.disc_zip = _ci(game, "media", "ui", "textures.zip") or game / "media" / "UI" / "Textures.zip"
        # the donor games' UI textures (the part maker logos), where the converters' staging puts them; a names-only
        # refresh stages none, so the strings pack installed before (made from them, result-checked) is read too
        roots = {"fm3": data / "fm3" / "disc1", "fh1": data / "horizon" / "disc", "fh2": data / "fh2" / "disc"}
        roots.update(donors or {})
        self.donor_zips = {g: _ci(Path(r), "media", "ui", "textures.zip") for g, r in roots.items()}
        self.tu_dirs = [data / "research" / "tu_media"]
        self.tu_zips = [data / "update" / "tu00000008" / "disc001" / "media.zip"]
        stores = [Path(store)] if store else []
        if not os.environ.get("FM4_DATA"):
            # the development tree: the test profile's installed packs, then the player's (read only)
            stores += [data / p / "0000000000000000" / "4D530910" / "00000002" for p in ("user-test", "user")]
        # the package's folder by name whatever its case (a case-sensitive file system)
        self.porsche = [d / "Media" / "DLCZips" / PORSCHE_ZIP for s in stores if s.is_dir()
                        for d in sorted(s.iterdir()) if d.name.upper() == PORSCHE_PACK]
        if fm4dlc:
            self.porsche += sorted(Path(fm4dlc).glob(f"*/Media/DLCZips/{PORSCHE_ZIP}"))
        self.installed = [d / "Media" / "DLCZips" / ZIP_NAME for s in stores if s.is_dir()
                          for d in sorted(s.iterdir()) if d.name.upper() == STRINGS_PACK.upper()]
        self.cache = {}

    def installed_entry(self, path):
        """An entry of the logos zip installed before (the shared strings pack's), or None."""
        if "installed" not in self.cache:
            from fzip import FZip
            got = {}
            for z in self.installed:
                if z.is_file():
                    try:
                        f = FZip(z)
                        got = {i.filename: f.read(i) for i in f.infos()}
                        f.close()
                    except (OSError, KeyError, ValueError):
                        got = {}
                    break
            self.cache["installed"] = got
        return self.cache["installed"].get(path)

    def read(self, spec):
        """The bytes of a source, or (None, why)."""
        if spec in self.cache:
            return self.cache[spec]
        kind, member = spec
        got = (None, "not found")
        try:
            if kind == "disc":
                got = ((_zip_entry(self.disc_zip, member), None) if self.disc_zip.is_file()
                       else (None, "the game's media\\UI\\Textures.zip is not here"))
            elif kind == "tu":
                got = (None, "the title update's files are not here")
                for d in self.tu_dirs:
                    if (d / member).is_file():
                        got = ((d / member).read_bytes(), None)
                        break
                else:
                    for z in self.tu_zips:
                        if z.is_file():
                            got = (_zip_entry(z, member), None)
                            break
            elif kind == "porsche":
                got = (None, "the Porsche Expansion pack is not installed")
                for z in self.porsche:
                    if z.is_file():
                        got = (_zip_entry(z, member), None)
                        break
            elif kind in self.donor_zips:
                z = self.donor_zips[kind]
                got = ((_zip_entry(z, member), None) if z is not None and z.is_file()
                       else (None, f"the {kind.upper()} files are not here"))
        except (OSError, KeyError, ValueError) as e:
            got = (None, f"unreadable ({e})")
        self.cache[spec] = got
        return got


def _job(args):
    """(index, result bytes or None, why) of one logo (a worker's job)."""
    i, src, tmpl, flags, pure = args
    try:
        return i, make(src, tmpl, flags, pure), None
    except (ValueError, RuntimeError) as e:
        return i, None, str(e)


PLACES = {"disc": "the game's media\\UI\\Textures.zip", "tu": "the title update's media.zip",
          "porsche": "the Porsche Expansion pack"}


def pick_source(sources, places, sha, px):
    """(bytes, None) of the first place that holds the known picture (by its bytes, else by its pixels), or
    (None, why)."""
    whys = []
    for spec in places:
        data, why = sources.read(spec)
        if data is not None and known(data, sha, px):
            return data, None
        if data is not None:
            why = f"{PLACES.get(spec[0], spec[0])} has another picture (another design or an edited file)"
        if why not in whys:
            whys.append(why)
    return None, "; ".join(whys)


def pick_template(sources, templates):
    """(bytes, None) of the first template that is a known one; with none known, the first that is there (the result
    check decides); or (None, why)."""
    there = []
    for spec, sha in templates:
        data, _why = sources.read(spec)
        if data is not None and sha256(data) == sha:
            return data, None
        if data is not None:
            there.append(data)
    if there:
        return there[0], None
    return None, "no template here (the game's media\\UI\\Textures.zip)"


def build_entries(sources, log=print, pure=False, jobs=None, logos=None, parts=None):
    """[(zip path, .xds bytes)] of every logo whose source is the known picture (LOGOS: by its bytes or its decoded
    pixels, from the first place that has it) and whose result is the recorded one (by its bytes or its pixels),
    sorted by path as FM4's zips are; each logo left out gets a log line (FM4's own stays). logos / parts: other
    tables than LOGOS / PART_LOGOS (the tests)."""
    logos = LOGOS if logos is None else logos
    work = []
    for i, (make_name, base, slot, places, src_sha, src_px, templates, _out, _opx) in enumerate(logos):
        what = f"the {make_name} logo {slot}"
        src, why = pick_source(sources, places, src_sha, src_px)
        tmpl = src
        if src is not None and templates is not None:
            tmpl, why = pick_template(sources, templates)
        if src is None or tmpl is None:
            log(f"  logos: {what} left out, FM4's own stays: {why}")
            continue
        work.append((i, src, tmpl, FLAGS[slot], pure))
    if not work:
        return sorted(part_entries(sources, log=log, pure=pure, parts=parts), key=lambda e: e[0].lower())
    n = max(1, min(len(work), jobs or os.cpu_count() or 1))
    if pure or lib() is None:
        # the Python: one process per logo (the shadow's blur is the slow part)
        with ProcessPoolExecutor(max_workers=n) as pool:
            done = list(pool.map(_job, work))
    else:
        # the C releases the GIL: threads
        with ThreadPoolExecutor(max_workers=n) as pool:
            done = list(pool.map(_job, work))
    out = []
    for i, data, why in done:
        make_name, base, slot, _p, _ss, _sp, _t, out_sha, out_px = logos[i]
        if data is not None and not known(data, out_sha, out_px):
            data, why = None, "the result differs from the recorded one"
        if data is None:
            log(f"  logos: the {make_name} logo {slot} left out, FM4's own stays: {why}")
            continue
        out.append((zip_path(base, slot), data))
    out += part_entries(sources, log=log, pure=pure, parts=parts)
    out.sort(key=lambda e: e[0].lower())
    return out


def part_entries(sources, log=print, pure=False, parts=None):
    """[(zip path, .xds bytes)] of the part maker logos (PART_LOGOS): from the first donor copy that is a known one (by
    its bytes or its decoded pixels), or, with none here, the installed pack's copy; each result checked against the
    recorded one. A logo with neither is left out with a log line (the tile stays empty, as in FM4)."""
    out = []
    for maker, decal, slot, srcs, tmpl_spec, tmpl_sha in (PART_LOGOS if parts is None else parts):
        what = f"the {maker} part logo {slot}"
        path = part_zip_path(decal, slot)
        tmpl, why = sources.read(tmpl_spec)
        if tmpl is not None and sha256(tmpl) != tmpl_sha:
            tmpl, why = None, "its template is not the known one (another version of the file)"
        data = None
        if tmpl is not None:
            why = "no donor game's copy here"
            for game, member, src_sha, out_sha, src_px in srcs:
                src, _w = sources.read((game, member))
                if src is None:
                    continue
                if not known(src, src_sha, src_px):
                    why = f"the {game.upper()} copy is not the known one"
                    continue
                try:
                    data = part(src, tmpl, pure)
                except (ValueError, RuntimeError) as e:
                    data, why = None, str(e)
                if data is not None and sha256(data) != out_sha:
                    data, why = None, "the result differs from the recorded one"
                if data is not None:
                    break
        if data is None:
            have = sources.installed_entry(path)
            if have is not None and sha256(have) in {s[3] for s in srcs}:
                data = have
        if data is None:
            log(f"  logos: {what} left out (an empty tile, as in FM4): {why}")
            continue
        out.append((path, data))
    return out


def write(path, entries):
    """The logos zip (stored entries, FM4's zip layout), re-read and checked."""
    from fzip import write_zip, check_layout
    write_zip(path, entries, method=0)
    check_layout(path)


# ------------------------------------------------------------------------------------------------------ commands --

def _sources(args):
    return Sources(store=args.fm4_store, fm4dlc=args.fm4_dlc)


def cmd_build(args):
    entries = build_entries(_sources(args), pure=args.pure)
    if not entries:
        print("logos: none made")
        return 1
    write(args.out, entries)
    print(f"{args.out}: {len(entries)} logos, sha256 {sha256(Path(args.out).read_bytes())}")
    return 0


def cmd_check(args):
    src = _sources(args)
    bad = 0
    ways = [("C", False)] if lib() is not None else []
    if args.pure or not ways:
        ways.append(("Python", True))
    for name, pure in ways:
        lines = []
        got = dict(build_entries(src, log=lines.append, pure=pure))
        for ln in lines:
            print(ln)
        for make_name, base, slot, *_rest in LOGOS:
            data = got.get(zip_path(base, slot))
            ok = data is not None
            msg = "the recorded result" if ok else "not made (above)"
            if ok and sha256(data) != _rest[4]:
                msg = "the recorded picture (other bytes: another edition's template)"
            if ok and args.png_dir:
                png = Path(args.png_dir) / {"POR": "Porsche_POR"}.get(base, base) / f"{slot}.png"
                w, h, want, _ = xds.read_png(png)
                w2, h2, have = xds.Xds(data, "result").decode_rgba()
                same = (w, h, bytes(want)) == (w2, h2, bytes(have))
                diff = sum(1 for k in range(0, len(want), 4) if want[k:k + 4] != have[k:k + 4]) if not same else 0
                msg += f"; pixels {'identical to' if same else f'{diff} differ from'} {png.name}"
                ok = ok and same
            bad += not ok
            print(f"  {name:6} {make_name:10} {slot:22} {'OK ' if ok else 'BAD'} {msg}")
        for maker, decal, slot, srcs, _t, _ts in PART_LOGOS:
            data = got.get(part_zip_path(decal, slot))
            ok = data is not None and sha256(data) in {s[3] for s in srcs}
            bad += not ok
            print(f"  {name:6} {maker:15} {slot:22} {'OK ' if ok else 'BAD'} "
                  f"{'a recorded result' if ok else 'not made (above)'}")
    print("OK" if not bad else f"{bad} problem(s)")
    return 1 if bad else 0


def cmd_export(args):
    out = Path(args.dir)
    for path, data in build_entries(_sources(args), pure=args.pure):
        w, h, rgba = xds.Xds(data, path).decode_rgba()
        p = out / (path.split("/")[-2] + "__" + path.split("/")[-1].replace(".xds", ".png"))
        xds.write_png(str(p), w, h, rgba)
        print(p)
    return 0


def _made_up_image(rnd, w, h):
    """A white card with a drop shadow, dark lettering, a coloured emblem and noise: every branch of the recipe."""
    px = bytearray(w * h * 4)
    x0, y0 = rnd.randrange(0, max(1, w // 4)), rnd.randrange(0, max(1, h // 4))
    x1, y1 = rnd.randrange(min(w - 1, x0 + 2), w), rnd.randrange(min(h - 1, y0 + 2), h)
    for y in range(h):
        for x in range(w):
            k = (y * w + x) * 4
            if x0 <= x <= x1 and y0 <= y <= y1:
                v = rnd.choice((255, 255, 254, 250, 247, 246, 240))
                px[k:k + 4] = bytes((v, v, v, rnd.choice((255, 255, 251, 250, 200))))
            elif rnd.random() < 0.5:
                px[k:k + 4] = bytes((0, 0, 0, rnd.randrange(0, 120)))
            else:
                px[k:k + 4] = bytes(rnd.randrange(256) for _ in range(4))
    for _ in range(rnd.randrange(1, 6)):          # dark grey lettering and coloured blocks
        bx, by = rnd.randrange(w), rnd.randrange(h)
        bw, bh = rnd.randrange(1, max(2, w // 3)), rnd.randrange(1, max(2, h // 3))
        coloured = rnd.random() < 0.4
        for y in range(by, min(h, by + bh)):
            for x in range(bx, min(w, bx + bw)):
                k = (y * w + x) * 4
                if coloured:
                    px[k:k + 3] = bytes((rnd.randrange(150, 256), rnd.randrange(0, 80), rnd.randrange(0, 256)))
                else:
                    v = rnd.randrange(0, 160)
                    px[k:k + 3] = bytes((v, v + rnd.randrange(0, 20) if v < 236 else v, v))
                px[k + 3] = rnd.choice((255, 255, 130, 129, 128, 60, 0))
    return px


def _made_up_xds(rnd, w, h):
    """A one-level 8_8_8_8 texture of w x h: tiled or linear, any endian and swizzle, random bytes."""
    import struct
    tiled = rnd.random() < 0.7
    pitch = xds.align(w, 32) + 32 * rnd.randrange(0, 2)
    fmt = rnd.choice((6, 14, 50))
    endian = rnd.randrange(4)
    sw = [rnd.choice((0, 1, 2, 3, 3, 4, 5)) for _ in range(4)]
    level = xds.align(pitch * 4 * xds.align(h, 32), 4096)
    d0 = (0x80000000 if tiled else 0) | ((pitch >> 5) << 22) | 0xFE
    d1 = fmt | (endian << 6)
    d2 = (w - 1) | ((h - 1) << 13)
    d3 = sum(s << (1 + 3 * i) for i, s in enumerate(sw))
    head = struct.pack(">7I", 3, 1, 0, 0, 0, 0xFFFF0000, 0xFFFF0000) + struct.pack(">6I", d0, d1, d2, d3, 0, 0x200)
    tail = bytes(rnd.randrange(256) for _ in range(rnd.choice((0, 0, 4096))))
    return head + bytes(rnd.randrange(256) for _ in range(level)) + tail


def cmd_selftest(args):
    if lib() is None:
        print("selftest: the C library (fm4native with fm4logos) is not there: set FM4_NATIVE_LIB")
        return 1
    rnd = random.Random(1234)
    bad = 0
    for r in range(args.rounds):
        w, h = rnd.choice(((1, 1), (2, 3), (5, 4), (17, 9), (40, 23), (64, 31), (33, 70)))
        img = _made_up_image(rnd, w, h)
        for flags in (0, WHITEN, WHITEN | SHADOW, SHADOW):
            if recipe_c(img, w, h, flags) != recipe_py(img, w, h, flags):
                print(f"  round {r}: the recipe differs ({w}x{h}, flags {flags})")
                bad += 1
        data = _made_up_xds(rnd, w, h)
        want = xds.Xds(data, "made-up").decode_rgba()
        got = decode_c(data)
        if got != (want[0], want[1], bytes(want[2])):
            print(f"  round {r}: decode differs ({w}x{h})")
            bad += 1
        try:
            want = xds.Xds(data, "made-up").encode_rgba(w, h, img)
        except ValueError:
            want = None
        if encode_c(data, w, h, img) != want:
            print(f"  round {r}: encode differs ({w}x{h})")
            bad += 1
        src = _made_up_xds(rnd, w, h)
        if make_c(src, data, WHITEN | SHADOW) != make_py(src, data, WHITEN | SHADOW):
            print(f"  round {r}: make differs ({w}x{h})")
            bad += 1
        # a part maker logo: the source into a template of another size (the logo may not fit: both refuse)
        tw, th = rnd.choice(((w, h), (w + 7, h + 3), (max(1, w - 3), h + 5), (40, 23)))
        tmpl = _made_up_xds(rnd, tw, th)
        got = []
        for fn in (part_c, part_py):
            try:
                got.append(fn(src, tmpl))
            except ValueError:
                got.append(None)
        if got[0] != got[1]:
            print(f"  round {r}: part differs ({w}x{h} into {tw}x{th})")
            bad += 1
    # textures the C refuses: another size, cut short, a compressed format (it reads 8_8_8_8 only), a template with
    # more than one level (fetch dword 1 the format, dword 4 the last mip level)
    import struct
    data = _made_up_xds(rnd, 8, 8)
    refused = [encode_c(data, 9, 8, bytes(9 * 8 * 4)) is None, decode_c(data[:100]) is None,
               decode_c(data[:32] + struct.pack(">I", 18) + data[36:]) is None,
               encode_c(data[:44] + struct.pack(">I", 1 << 6) + data[48:], 8, 8, bytes(256)) is None]
    if not all(refused):
        print(f"  refusals: {refused}")
        bad += 1
    print(f"selftest: {args.rounds} rounds of made-up images and textures, C == Python" if not bad
          else f"selftest: {bad} difference(s)")
    bad += _editions_made_up(random.Random(4321))
    if args.sources and not bad:
        bad += _editions_real(args)
    if args.sources and not bad:
        src = Sources(fm4dlc=args.fm4_dlc)
        lines = []
        got = build_entries(src, log=lines.append)
        if not got and all("not here" in ln or "not installed" in ln for ln in lines):
            print("selftest --sources: this PC has none of the sources, skipped")
        else:
            for ln in lines:
                print(ln)
            print(f"selftest --sources: {len(got)} of {len(LOGOS) + len(PART_LOGOS)} logos made by the C equal the "
                  f"recorded results")
            bad += len(got) != len(LOGOS) + len(PART_LOGOS)
            # every donor copy of the part maker logos here: the C equals the Python and the recorded result
            for maker, decal, slot, srcs, tmpl_spec, _tsha in PART_LOGOS:
                tmpl, _ = src.read(tmpl_spec)
                for game, member, _ssha, out_sha, _spx in srcs:
                    s, _ = src.read((game, member))
                    if s is None or tmpl is None:
                        continue
                    c, p = part_c(s, tmpl), part_py(s, tmpl)
                    if c != p or sha256(c) != out_sha:
                        print(f"  {maker} {slot} from {game}: C {'==' if c == p else '!='} Python, "
                              f"{'the' if sha256(c) == out_sha else 'not the'} recorded result")
                        bad += 1
    return 1 if bad else 0


class _Places:
    """A made-up install for the edition tests: {spec: bytes}; Sources.read's answers."""

    def __init__(self, files):
        self.files = files

    def read(self, spec):
        data = self.files.get(spec)
        return (data, None) if data is not None else (None, f"{spec[1]} is not here")

    def installed_entry(self, path):
        return None


def _identity_xds(rnd, w, h):
    """A made-up one-level texture whose four channels are its four components (every pixel byte counts)."""
    import struct
    data = bytearray(_made_up_xds(rnd, w, h))
    data[0x28:0x2C] = struct.pack(">I", sum(i << (1 + 3 * i) for i in range(4)))
    return bytes(data)


def _editions_made_up(rnd):
    """Where a logo's source and template are on each edition, on made-up textures (no game files): the update's
    copy, a Rev 1 disc's (no update, its own template replaced), another packing of the same pixels, another picture
    (refused); the C and the Python the same. Returns the number of failures."""
    bad = 0
    w, h = 40, 23
    tex = _identity_xds(rnd, w, h)
    src = xds.Xds(tex, "src").encode_rgba(w, h, _made_up_image(rnd, w, h))
    tmpl = _identity_xds(rnd, w, h)
    import struct
    # the update's copy as a Rev 1 disc has it at the template's path: a mip chain (fetch dword 4: the last level)
    mip_chain = tmpl[:0x2C] + struct.pack(">I", 3 << 6) + tmpl[0x30:]
    slot = "Manufacturer_Logos_LG"
    out = make_py(src, tmpl, FLAGS[slot])
    row = ("Made", "Made", slot, (("tu", "u"), ("disc", "own")), sha256(src), pixels_sha256(src),
           ((("disc", "own_t"), sha256(tmpl)), (("disc", "other_t"), sha256(tmpl))), sha256(out), pixels_sha256(out))
    other = bytearray(src)
    other[0x34 + xds.Xds(src, "s").fetch.base_address] ^= 0x5A    # a byte of the first texel: another picture
    cases = (
        # (name, files, made, the same bytes as the recorded result)
        ("US / Japan / Europe: the update's copy, the disc's template",
         {("tu", "u"): src, ("disc", "own_t"): tmpl}, True, True),
        ("Rev 1: no update, the disc's own copy; its own template replaced by a mip chain, the other one taken",
         {("disc", "own"): src, ("disc", "own_t"): mip_chain, ("disc", "other_t"): tmpl}, True, True),
        ("another packing of the same pixels (bytes after the level)",
         {("tu", "u"): src + bytes(4096), ("disc", "own_t"): tmpl}, True, True),
        ("no known template: another one of the slot, the result checked by its pixels",
         {("tu", "u"): src, ("disc", "own_t"): tmpl + bytes(4096)}, True, False),
        ("another picture in the update, none on the disc: refused",
         {("tu", "u"): bytes(other), ("disc", "own_t"): tmpl}, False, False),
        ("no update, the disc's copy another picture (the original disc's design): refused",
         {("disc", "own"): bytes(other), ("disc", "own_t"): tmpl}, False, False),
        ("no copy at all: refused", {("disc", "own_t"): tmpl}, False, False),
        ("no template at all: refused", {("tu", "u"): src}, False, False),
    )
    for name, files, made, same in cases:
        got = []
        for pure in (False, True) if lib() is not None else (True,):
            lines = []
            e = build_entries(_Places(files), log=lines.append, pure=pure, jobs=1, logos=(row,), parts=())
            got.append((e, lines))
        e, lines = got[0]
        ok = all(g == got[0] for g in got)
        ok = ok and (len(e) == 1) == made and (not made or (sha256(e[0][1]) == sha256(out)) == same)
        ok = ok and (made or any("left out" in ln for ln in lines))
        if made and not same:
            ok = ok and pixels_sha256(e[0][1]) == pixels_sha256(out)
        if not ok:
            print(f"  editions (made-up): {name}: FAILED ({len(e)} made; {lines})")
            bad += 1
    print("selftest editions (made-up): " + ("every case as expected" if not bad else f"{bad} case(s) failed"))
    return bad


def _editions_real(args):
    """This PC's game files laid out as other editions would have them, the logos made from each: a Rev 1 disc (its
    Textures.zip with the update's Wiesmann at the disc's paths, no update installed), and, with --eu-tu, the European
    final update's media.zip in place of ours: every logo the recorded result. A source with one byte of its pixels
    changed is refused. Skipped where the files aren't. Returns the number of failures."""
    import shutil
    import tempfile
    from fzip import FZip, write_zip
    base = Sources(fm4dlc=args.fm4_dlc)
    if not base.disc_zip.is_file() or not base.tu_zips[0].is_file() or not base.porsche:
        print("selftest editions (this PC's files): the disc, the update or the Porsche pack isn't here, skipped")
        return 0
    want = dict(build_entries(base, log=lambda s: None))
    bad = 0
    if len(want) != len(LOGOS) + len(PART_LOGOS):
        print("  editions: this PC's own install doesn't give every logo")
        return 1
    donors = {g: (z.parents[2] if z is not None else Path("-")) for g, z in base.donor_zips.items()}
    store = Path(base.porsche[0]).parents[3]
    tmp = Path(tempfile.mkdtemp(prefix="fm4logos-"))
    try:
        disc, tu = FZip(base.disc_zip), FZip(base.tu_zips[0])
        names = {spec[1] for row in LOGOS for spec in row[3] if spec[0] == "disc"}
        names |= {spec[1] for row in LOGOS if row[6] for spec, _ in row[6]}
        names |= {p[4][1] for p in PART_LOGOS}
        entries = []
        for n in sorted(names, key=str.lower):
            if "wiesmann" in n.lower():
                # the Rev 1 disc: the update's file at the disc's path
                entries.append((n, tu.read(tu.find(f"ui/textures/{n.lower()}"))))
            else:
                entries.append((n, disc.read(disc.find(n))))
        disc.close()
        tu.close()
        game = tmp / "rev1" / "game" / "Media" / "UI"
        game.mkdir(parents=True)
        write_zip(game / "Textures.zip", entries, method=0)
        rev1 = Sources(store=store, fm4_root=tmp / "rev1" / "game", data=tmp / "rev1" / "data", donors=donors)
        layouts = [("Rev 1 (no update; the update's Wiesmann in the disc's Textures.zip)", rev1)]
        if getattr(args, "eu_tu", None):
            eu = Path(args.eu_tu)
            eu = eu if eu.is_file() else _ci(eu, "media.zip")
            data = tmp / "eu" / "data"
            (data / "update" / "tu00000008" / "disc001").mkdir(parents=True)
            shutil.copyfile(eu, data / "update" / "tu00000008" / "disc001" / "media.zip")
            layouts.append(("the European final update's media.zip",
                            Sources(store=store, fm4_root=base.disc_zip.parents[2], data=data, donors=donors)))
        for name, s in layouts:
            lines = []
            got = dict(build_entries(s, log=lines.append))
            same = got == want
            print(f"selftest editions: {name}: {len(got)} of {len(want)} logos, "
                  f"{'byte for byte the recorded results' if same else 'NOT the recorded results'}")
            for ln in lines:
                print(ln)
            bad += not same
        # one byte of the Wiesmann's pixels changed: refused
        tu_bytes = rev1.read(_wiesmann_places("Manufacturer_Logos_SM")[1])[0]
        changed = bytearray(tu_bytes)
        changed[0x34 + xds.Xds(tu_bytes, "w").fetch.base_address + 0x1000] ^= 0xFF   # a texel of the second tile
        row = next(r for r in LOGOS if r[0] == "Wiesmann" and r[2] == "Manufacturer_Logos_SM")
        files = {spec: rev1.read(spec)[0] for spec, _ in row[6]}
        files[row[3][1]] = bytes(changed)
        lines = []
        got = build_entries(_Places(files), log=lines.append, logos=(row,), parts=())
        refused = not got and any("another picture" in ln for ln in lines)
        print(f"selftest editions: a Wiesmann with one byte of its pixels changed: "
              f"{'refused' if refused else 'NOT refused'} ({'; '.join(lines)})")
        bad += not refused
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--fm4-store", help="a content store's 00000002 folder (the Porsche pack installed there)")
        p.add_argument("--fm4-dlc", default=str(DATA / "horizon" / "fm4dlc"))
        p.add_argument("--pure", action="store_true", help="the Python recipe, not the C")
    b = sub.add_parser("build")
    b.add_argument("out")
    common(b)
    c = sub.add_parser("check")
    c.add_argument("--png-dir")
    common(c)
    e = sub.add_parser("export")
    e.add_argument("dir")
    common(e)
    s = sub.add_parser("selftest")
    s.add_argument("rounds", nargs="?", type=int, default=40)
    s.add_argument("--sources", action="store_true")
    s.add_argument("--eu-tu", help="with --sources: the European final update's media.zip (or its folder), laid out "
                                   "in place of ours")
    common(s)
    args = ap.parse_args()
    return {"build": cmd_build, "check": cmd_check, "export": cmd_export, "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
