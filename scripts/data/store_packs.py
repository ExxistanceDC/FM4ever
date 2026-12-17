"""Which packages in a content store's
00000002 folder FM4ever Setup knows.

FM4ever Setup puts three kinds of package there: FM4's own (Disc 2's four car packs and the 16 download packs, each under
its content id: content\\inventory.json's disc2_pack and dlc rows, file_name), FM4ever's (4d53091048xxxxxx: the ported cars,
the shared strings pack, the game's rule packages; 4d53091054xxxxxx: the ported tracks and the homespaces), and nothing else.
A player or a mod can put anything else there (a third-party car pack), and the game lists every folder there as a pack.
The builders that read "the FM4 packs installed" (hzstrings.py: the string and camera zips the shared strings pack is built
on; event_fields.py: the database patches of the career opponents; convert_sources.py: an FM4 pack's files) read only the
packages named here, so a foreign package never becomes the strings pack's base, never stops its build and never adds cars
to the career fields.

Stdlib only.

    python store_packs.py list <00000002 folder>     every package there, by kind, with its string and camera zips
    python store_packs.py --self-test [<folder>]     the lists against content\\inventory.json (the dev tree); with a
                                                     folder, also the builders on a made-up store there
"""
import re
import sys
from pathlib import Path

# FM4's packages (content ids, lower case): Disc 2's car packs 1-4, then the download packs by offer (21 .. 39). The same
# names as FM4_DISC2 / FM4_DLC (the self-test checks them against content\inventory.json). FM4's
# other releases of a pack are installed under the row's name, so they are these too.
FM4_PACKAGES = frozenset(n.lower() for n in (
    "4d53091000000001", "4d53091000000002", "4d53091000000003", "4d53091000000004",
    "94C659329A894CFA993A7812251D576B679DA1894D", "D1DADAA63AB240414B1F622085D1F510E88B69664D",
    "7C0F4CA8637A2D21DADF8CFFD95FE4030DBC39994D", "64D95BE3A03AC3E0F199C7C3781905ADFBB027904D",
    "02FD0FBF9C779FC99AF3AAE85384D4DEFF9965F94D", "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D",
    "D25038F972490F21C032FAAD3419A3EC8237DECB4D", "B89484FC8CB21D3FE5E9101B36C6574FE7B62B4E4D",
    "6EB9846573291B24E07C18394525CEDA72A8DAF74D", "DBA95078A664DE7B07DB3711D0C1FDF9D7DFA1524D",
    "E3470A83732B9093D220BF7D6506FB30517900064D", "97243B2ADB34E1CA93D0214B9F8B5F3A88EAD5374D",
    "4BCFA3FDBC6A71994EB7F02F70954B928B677EA54D", "319143B00C605B32FE7622B5C0089E17296AA0E44D",
    "D620E4F8AFFB94F47E8E307CDAF7DFAFB344C35C4D", "C813A366DDDE93809282E6521FF54FC88A46EF7C4D"))
# FM4ever's own packages: 4d53091048 (cars, the strings pack, rule packages), 4d53091054 (tracks, homespaces) + 6 hex digits
OURS = re.compile(r"^4d530910(48|54)[0-9a-f]{6}$", re.I)
# a replace (pack_install.py) that stopped part way leaves one of these beside the package
LEFTOVER_SUFFIXES = (".fm4old", ".fm4new")
ZIP_KINDS = ("StringTables", "cameras")


def is_fm4(name):
    return name.lower() in FM4_PACKAGES


def is_ours(name):
    return bool(OURS.match(name))


def is_leftover(name):
    low = name.lower()
    return any(low.endswith(s) for s in LEFTOVER_SUFFIXES)


def kind(name):
    """'fm4' | 'ours' | 'leftover' (a half-done replace of one of ours) | 'foreign'."""
    if is_fm4(name):
        return "fm4"
    if is_ours(name):
        return "ours"
    if is_leftover(name) and is_ours(name.rsplit(".", 1)[0]):
        return "leftover"
    return "foreign"


def packages(store):
    """The package folders of a 00000002 folder, sorted by name without case (none when it isn't there)."""
    store = Path(store) if store else None
    if store is None or not store.is_dir():
        return []
    return sorted((d for d in store.iterdir() if d.is_dir()), key=lambda d: d.name.lower())


def zip_priorities(pkg):
    """{kind: [priority, ...]} of a package's Media\\DLCZips\\<kind>_pri_<n>.zip (StringTables, cameras), any case."""
    out = {k: [] for k in ZIP_KINDS}
    media = next((d for d in pkg.iterdir() if d.is_dir() and d.name.lower() == "media"), None) if pkg.is_dir() else None
    dz = next((d for d in media.iterdir() if d.is_dir() and d.name.lower() == "dlczips"), None) if media else None
    if dz is None:
        return out
    for f in dz.iterdir():
        m = re.match(r"^(stringtables|cameras)_pri_(\d+)\.zip$", f.name, re.I)
        if m and f.is_file():
            out["StringTables" if m.group(1).lower() == "stringtables" else "cameras"].append(int(m.group(2)))
    return {k: sorted(v) for k, v in out.items()}


def header_name(store, name):
    """The display name in the package's .header (Headers\\00000002\\<name>.header: XCONTENT_AGGREGATE_DATA, UTF-16BE at
    +8, 128 characters), or '' when there is none or it can't be read."""
    hdr = Path(store).parent / "Headers" / "00000002" / f"{name}.header"
    try:
        raw = hdr.read_bytes()[8:8 + 256]
    except OSError:
        return ""
    text = raw.decode("utf-16-be", errors="replace").split("\0", 1)[0]
    return "".join(c for c in text if c.isprintable()).strip()


def foreign(store):
    """[(folder, display name, {kind: [priorities]})] of the packages FM4ever Setup didn't put there."""
    return [(d.name, header_name(store, d.name), zip_priorities(d)) for d in packages(store) if kind(d.name) == "foreign"]


def describe(entry):
    """One package of foreign() as a log line's text."""
    name, display, zips = entry
    parts = [f"{k}_pri_{p}.zip" for k in ZIP_KINDS for p in zips[k]]
    return (f"{name}" + (f" ({display!r})" if display else "") + ": "
            + (", ".join(parts) if parts else "no string or camera zip"))


def _self_test(work=None):
    import json
    inv = Path(__file__).resolve().parents[2] / "content" / "inventory.json"
    if not inv.is_file():
        print("store_packs self-test: no content\\inventory.json here, the list not compared")
    else:
        doc = json.loads(inv.read_text(encoding="utf-8"))
        rows = {s["file_name"].lower() for s in doc["sources"]
                if s.get("game") == "fm4" and s.get("kind") in ("disc2_pack", "dlc")}
        assert rows == FM4_PACKAGES, (sorted(rows - FM4_PACKAGES), sorted(FM4_PACKAGES - rows))
        ours = {p["package"].lower() for key in ("ports", "track_ports", "homespaces") for p in doc.get(key, [])}
        ours.add(doc["strings_pack"]["package"].lower())
        bad = sorted(p for p in ours if not is_ours(p))
        assert not bad, f"inventory packages not named as FM4ever's: {bad}"
    assert kind("4d53091000000003") == "fm4" and kind("e3470a83732b9093d220bf7d6506fb30517900064d") == "fm4"
    assert kind("4d53091048000507") == "ours" and kind("4D5309105400100A") == "ours"
    assert kind("4d53091048000507.fm4old") == "leftover" and kind("4d53091048000507.FM4NEW") == "leftover"
    assert kind("2A0B0C0D0E0F101112131415161718191A1B1C1D4D") == "foreign"
    assert kind("4d5309104800050") == "foreign" and kind("4d53091000000005") == "foreign"
    assert kind("DriftMaster.fm4old") == "foreign"
    if work:
        _builders_test(Path(work))
    print("store_packs self-test: OK")
    return 0


def _builders_test(work):
    """The builders that read the store take only FM4's and FM4ever's packages (9.6's cases): a third-party pack
    with a car folder, a string zip at 30000 and at 25040, a camera zip at 30000, a broken database patch, a copy of one
    of FM4ever's packages under another name of FM4ever's form."""
    import shutil
    import event_fields
    import hzstrings
    if work.exists():
        shutil.rmtree(work)
    store = work / "0000000000000000" / "4D530910" / "00000002"
    hdrs = store.parent / "Headers" / "00000002"
    hdrs.mkdir(parents=True)

    def pack(name, files, display=""):
        for rel, data in files.items():
            p = store / name / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        if display:
            hdrs.joinpath(f"{name}.header").write_bytes(bytes(8) + display.encode("utf-16-be").ljust(256, b"\0"))

    disc2 = "4d53091000000004"
    pack(disc2, {"Media/DLCZips/StringTables_pri_154.zip": b"z", "Media/DLCZips/0004_pri_65.zip": b"z"})
    pack("C813A366DDDE93809282E6521FF54FC88A46EF7C4D", {"Media/DLCZips/StringTables_pri_25039.zip": b"z",
                                                        "Media/DLCZips/cameras_pri_25039.zip": b"z"})
    pack("4d5309104800ffff", {"Media/DLCZips/StringTables_pri_25999.zip": b"z",
                              "Media/DLCZips/cameras_pri_25999.zip": b"z"})
    pack("4d53091048000507", {"Media/DLCZips/216_pri_65/media/db/patch/216000_merge.slt": b"x"})
    pack("4d53091048009999", {"Media/DLCZips/216_pri_65/media/db/patch/216000_merge.slt": b"x"})  # a renamed copy
    mod = "2A0B0C0D0E0F101112131415161718191A1B1C1D4D"
    pack(mod, {"Media/DLCZips/StringTables_pri_30000.zip": b"z", "Media/DLCZips/cameras_pri_30000.zip": b"z",
               "Media/DLCZips/9001_pri_65/media/cars/XXX_Mod_99/x.bin": b"z",
               "Media/DLCZips/9001_pri_65/media/db/patch/9001000_execute.sql": b"THIS IS NOT SQL"}, "Drift Master (test)")
    pack("C813A366FFFF", {"Media/DLCZips/StringTables_pri_25040.zip": b"z"})  # FM4's first digits, not FM4's
    empty = work / "fm4dlc"
    empty.mkdir()
    strings = hzstrings.fm4_string_zips(empty, store)
    cams = hzstrings.fm4_camera_zips(empty, store)
    assert [p for p, _ in strings] == [25039, 154], strings
    assert [p for p, _ in cams] == [25039], cams
    got = [d.name for d in event_fields.read_packages(store)]
    assert got == [disc2, "4d53091048000507", "4d53091048009999", "C813A366DDDE93809282E6521FF54FC88A46EF7C4D"], got
    f = foreign(store)
    assert [e[0] for e in f] == [mod, "C813A366FFFF"], f
    assert f[0][1] == "Drift Master (test)" and f[0][2] == {"StringTables": [30000], "cameras": [30000]}, f
    assert describe(f[0]) == (f"{mod} ('Drift Master (test)'): StringTables_pri_30000.zip, cameras_pri_30000.zip"), describe(f[0])
    shutil.rmtree(work)


def main(argv):
    if argv[:1] == ["--self-test"]:
        return _self_test(argv[1] if len(argv) > 1 else None)
    if len(argv) == 2 and argv[0] == "list":
        store = Path(argv[1])
        for d in packages(store):
            k = kind(d.name)
            zips = zip_priorities(d)
            z = ", ".join(f"{t}_pri_{p}" for t in ZIP_KINDS for p in zips[t])
            print(f"{k:8} {d.name}" + (f"  {header_name(store, d.name)!r}" if k == "foreign" else "") + (f"  {z}" if z else ""))
        return 0
    print(__doc__.split("\n\n")[-1])
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
