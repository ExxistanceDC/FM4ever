"""Putting a built package into a content store
without ever leaving it half copied, and
without leaving anything behind in the store.

FM4ever Setup re-converts a ported car, track or arcade car when the player updates it: the new pack is built
first, and only then does it replace the installed one. The installers used to delete the installed package and
copy the new one in its place, so a copy that failed part way (a full drive, a file held open) left neither.
`replace_package` copies the new one beside it first (<name>.fm4new), then swaps the two by renaming and removes
the old one: a failed copy leaves the installed package as it was. The copied bytes are the same as a plain copy.

The game lists every folder in the store's 00000002 folder as a pack, so nothing of a replace stays there: a
<name>.fm4old left by an earlier replace that stopped is put back when it is the only copy of its package, else moved
out to the saves folder's fm4_leftovers\\ (a <name>.fm4new, a part copy of FM4ever's own build, is deleted). A replace
sweeps its own package's; FM4ever Setup sweeps every package's once before its installs start (--sweep), since its
installs run side by side and another package's .fm4new / .fm4old may be a replace in progress. A rename the system
refuses for a moment (a file in the folder open in another process: another install reading the store, a virus
scanner) is tried again for a few seconds. A read-only file never stops the removal of
the old copy; and a file in the old copy that the new one doesn't have (one a player or a mod put in FM4ever's package)
is moved to fm4_leftovers\\<name>\\ rather than deleted. A normal replace leaves no fm4_leftovers folder.

Stdlib only; used by hzcar.py install (the cars, arcade cars and strings pack) and the track builders' installs
(tracks\\fm3env.py, fm3cut.py, fm1env.py).
"""
import os
import shutil
import stat
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import store_packs  # noqa: E402

LEFTOVERS = "fm4_leftovers"


def _writable_retry(func, path, _exc):
    """rmtree's error handler: a read-only file or folder (Windows refuses to delete one) made writable, then again."""
    os.chmod(path, stat.S_IWRITE | stat.S_IREAD | (stat.S_IEXEC if os.path.isdir(path) else 0))
    func(path)


def remove_tree(path):
    """shutil.rmtree, read-only files and folders included."""
    if sys.version_info >= (3, 12):
        shutil.rmtree(path, onexc=_writable_retry)
    else:
        shutil.rmtree(path, onerror=_writable_retry)


def leftovers_folder(dst):
    """Where leftovers of a replace into `dst`'s store go: <saves folder>\\fm4_leftovers for a store laid out as the
    game's (<root>\\0000000000000000\\4D530910\\00000002\\<name>), else beside the store folder."""
    dst = Path(dst)
    p = dst.parents
    if (len(p) > 3 and p[0].name == "00000002" and p[1].name.upper() == "4D530910"
            and p[2].name == "0000000000000000"):
        return p[3] / LEFTOVERS
    return dst.parent.parent / LEFTOVERS


def _free_name(folder, name):
    out = folder / name
    k = 2
    while out.exists():
        out = folder / f"{name}-{k}"
        k += 1
    return out


def set_aside(path, dst, log=print):
    """Moves a folder out of the store into fm4_leftovers (a new name there if one is taken); the path it went to."""
    keep = leftovers_folder(dst)
    keep.mkdir(parents=True, exist_ok=True)
    to = _free_name(keep, Path(path).name)
    os.rename(path, to)
    log(f"moved {Path(path).name} out of the content folder to {to}")
    return to


def sweep_leftovers(store, log=print, package=None):
    """Every <name>.fm4old / <name>.fm4new of FM4ever's packages in the store (package: only that package's): an .fm4old
    whose package is missing is the installed package an earlier replace stopped with, put back; another .fm4old (an
    installed package whose removal failed: it may hold a player's files) is moved out (set_aside); an .fm4new is a copy
    of FM4ever's own build that stopped part way, deleted.

    The whole store is swept only while nothing else installs into it (FM4ever Setup: once, before its install jobs
    start, `python pack_install.py --sweep <store>`): installs run side by side, and another package's .fm4new /
    .fm4old may be a replace in progress. replace_package sweeps its own package's only."""
    store = Path(store)
    if not store.is_dir():
        return
    for d in sorted(store.iterdir(), key=lambda d: d.name.lower()):
        if not d.is_dir() or store_packs.kind(d.name) != "leftover":
            continue
        base, suffix = d.name.rsplit(".", 1)
        if package is not None and base.lower() != package.lower():
            continue
        pkg = store / base
        if suffix.lower() == "fm4new":
            remove_tree(d)
        elif not pkg.exists():
            d.rename(pkg)
            log(f"{base}: put back from {d.name} (an earlier replace stopped part way)")
        else:
            set_aside(d, pkg, log)


def _files(root):
    """{relative path, lower case: relative path} of the files under root."""
    root = Path(root)
    return {str(f.relative_to(root)).lower(): f.relative_to(root) for f in root.rglob("*") if f.is_file()}


# How long a replace's rename is tried again while a file in the folder is open (Windows refuses to rename a folder
# holding an open file). The other installs beside this one read the store: hzbatch.py install's career opponents
# (event_fields.refresh) opens every package's zips for a moment, a track's among them while it is replaced; and a
# virus scanner opens the files just copied into <name>.fm4new.
RENAME_WAIT = 15.0


def _rename(src, to):
    """src.rename(to), tried again for up to RENAME_WAIT seconds while Windows refuses it (PermissionError: a file in
    src open in another process); then the error."""
    end = time.monotonic() + RENAME_WAIT
    pause = 0.05
    while True:
        try:
            return src.rename(to)
        except PermissionError:
            if time.monotonic() + pause > end:
                raise
            time.sleep(pause)
            pause = min(pause * 2, 1.0)


def replace_package(pkg, dst, log=print):
    """Copy the package folder `pkg` to `dst` (the content store's <name> folder), replacing what is there."""
    pkg, dst = Path(pkg), Path(dst)
    new = dst.with_name(dst.name + ".fm4new")
    old = dst.with_name(dst.name + ".fm4old")
    # an earlier replace of this package that stopped: its installed package put back, the rest moved out. Only this
    # package's: other installs run beside this one, and their .fm4new / .fm4old are in use (the store-wide sweep is
    # Setup's, before its installs start: --sweep)
    sweep_leftovers(dst.parent, log, package=dst.name)
    dst.parent.mkdir(parents=True, exist_ok=True)
    try:
        shutil.copytree(pkg, new)
    except BaseException:
        if new.exists():
            remove_tree(new)
        raise
    try:
        # a file of the installed pack held open (antivirus, the game) fails this first rename: the new copy goes
        # too, so no <name>.fm4new is left in the store, where the game would take it for a pack
        if dst.exists():
            _rename(dst, old)
        _rename(new, dst)
    except BaseException:
        if old.exists() and not dst.exists():
            _rename(old, dst)
        if new.exists():
            remove_tree(new)
        raise
    if old.exists():
        # files the new package doesn't have (put in FM4ever's package by hand or by a mod) are kept, out of the store
        extra = sorted(set(_files(old)) - set(_files(dst)))
        if extra:
            keep = _free_name(leftovers_folder(dst), dst.name)
            rel = _files(old)
            for k in extra:
                to = keep / rel[k]
                to.parent.mkdir(parents=True, exist_ok=True)
                os.rename(old / rel[k], to)
            log(f"{dst.name}: {len(extra)} file(s) the new package doesn't have kept in {keep}")
        try:
            remove_tree(old)
        except OSError as e:
            # still held (a file open in another program): out of the store all the same, the replace is done
            log(f"{old.name}: couldn't be deleted ({e})")
            set_aside(old, dst, log)


def _parallel_test(store, work, make, held, listing):
    """Two installs into the same store at once (FM4ever Setup installs cars and tracks side by side): a car's replace
    held at each of its in-flight states (its .fm4new copied; its installed package renamed to .fm4old, the new one not
    in yet) while a track's replace runs from start to end. Both go through, and nothing is left in the store."""
    import threading
    car, track = store / "4d53091048000615", store / "4d53091054001010"
    make(work / "car_v1", "car v1")
    make(work / "car_v2", "car v2")
    make(work / "track_v1", "track v1")
    make(work / "track_v2", "track v2")
    replace_package(work / "car_v1", car, lambda _m: None)
    real_copytree, real_rename = shutil.copytree, Path.rename
    for phase in ("copied", "renamed aside"):
        reached, go_on = threading.Event(), threading.Event()

        def copy_then_wait(src, d, *a, **k):
            out = real_copytree(src, d, *a, **k)
            if phase == "copied" and Path(d).name == car.name + ".fm4new":
                reached.set()
                go_on.wait(60)
            return out

        def rename_then_wait(self, target):
            out = real_rename(self, target)
            if phase == "renamed aside" and Path(self) == car and Path(target).name == car.name + ".fm4old":
                reached.set()
                go_on.wait(60)
            return out
        errors = {}
        want = "car v2" if phase == "copied" else "car v1"

        def install_car():
            try:
                replace_package(work / ("car_v2" if want == "car v2" else "car_v1"), car, lambda _m: None)
            except BaseException as e:  # noqa: BLE001 - reported below
                errors["car"] = e
        shutil.copytree, Path.rename = copy_then_wait, rename_then_wait
        try:
            t = threading.Thread(target=install_car)
            t.start()
            assert reached.wait(60), f"{phase}: the car's replace never got there"
            try:
                replace_package(work / ("track_v2" if phase == "copied" else "track_v1"), track, lambda _m: None)
            except BaseException as e:  # noqa: BLE001
                errors["track"] = e
            finally:
                go_on.set()
                t.join(60)
        finally:
            shutil.copytree, Path.rename = real_copytree, real_rename
        assert not t.is_alive(), f"{phase}: the car's replace never ended"
        assert not errors, f"{phase}: installs side by side failed: {errors!r}"
        assert held(car) == want and held(track) == ("track v2" if phase == "copied" else "track v1"), phase
        assert car.name + ".fm4new" not in listing() and car.name + ".fm4old" not in listing(), (phase, listing())
        assert track.name + ".fm4new" not in listing() and track.name + ".fm4old" not in listing(), (phase, listing())
    # another install reading the track's package (the career opponents open every package's zips) as the track is
    # replaced: on Windows the open file refuses the rename aside until it is closed; the replace waits for it
    reader = open(track / "Media" / "DLCZips" / "40_pri_65.zip", "rb")
    closer = threading.Timer(0.5, reader.close)
    closer.start()
    try:
        replace_package(work / "track_v2", track, lambda _m: None)
    finally:
        closer.join()
        reader.close()
    assert held(track) == "track v2" and track.name + ".fm4old" not in listing(), listing()


def _self_test(work):
    """python pack_install.py --self-test <empty folder> (ctest fm4ever_setup_pack_install): a replace keeps the
    installed package when the copy fails, replaces it when it succeeds, recovers an interrupted swap, and leaves
    nothing in the store whatever an earlier one left."""
    work = Path(work)
    if work.exists():
        remove_tree(work)
    root = work / "user"
    store = root / "0000000000000000" / "4D530910" / "00000002"
    dst = store / "4d53091048000614"
    keep = root / LEFTOVERS
    quiet = []

    def make(folder, text):
        (folder / "Media" / "DLCZips").mkdir(parents=True)
        (folder / "Media" / "DLCZips" / "40_pri_65.zip").write_text(text)

    def held(folder):
        return (folder / "Media" / "DLCZips" / "40_pri_65.zip").read_text()

    def listing():
        return sorted(os.listdir(store))

    make(work / "old_build", "old")
    make(work / "new_build", "new")
    replace_package(work / "old_build", dst, quiet.append)
    assert held(dst) == "old"
    # a copy that fails part way: the installed package as it was, nothing left beside it
    real = shutil.copytree

    def failing(src, d, *a, **k):
        Path(d).mkdir(parents=True)
        (Path(d) / "part").write_text("half")
        raise OSError("disk full (test)")
    shutil.copytree = failing
    try:
        replace_package(work / "new_build", dst, quiet.append)
        raise AssertionError("the failed copy did not raise")
    except OSError:
        pass
    finally:
        shutil.copytree = real
    assert held(dst) == "old", "the installed package changed on a failed copy"
    assert listing() == [dst.name], listing()
    # a good copy replaces it
    replace_package(work / "new_build", dst, quiet.append)
    assert held(dst) == "new"
    assert listing() == [dst.name], listing()
    # a swap stopped between its renames (the old one renamed aside, the new one not in yet): put back, then replaced
    dst.rename(dst.with_name(dst.name + ".fm4old"))
    make(dst.with_name(dst.name + ".fm4new"), "half")
    replace_package(work / "old_build", dst, quiet.append)
    assert held(dst) == "old" and listing() == [dst.name], listing()
    # the installed package can't be renamed aside (a file in it held open): it stays, and no new copy is left
    real_rename = Path.rename

    def held_open(self, target):
        if Path(self) == dst:
            raise PermissionError("a file in it is open (test)")
        return real_rename(self, target)
    Path.rename = held_open
    wait = RENAME_WAIT
    globals()["RENAME_WAIT"] = 0.3
    try:
        replace_package(work / "new_build", dst, quiet.append)
        raise AssertionError("the failed rename did not raise")
    except PermissionError:
        pass
    finally:
        Path.rename = real_rename
        globals()["RENAME_WAIT"] = wait
    assert held(dst) == "old", "the installed package changed when it couldn't be renamed aside"
    assert listing() == [dst.name], listing()
    # held for a moment only (another install reading the store): tried again, the replace goes through
    refusals = [2]

    def held_briefly(self, target):
        if Path(self) == dst and refusals[0]:
            refusals[0] -= 1
            raise PermissionError("a file in it is open for a moment (test)")
        return real_rename(self, target)
    Path.rename = held_briefly
    try:
        replace_package(work / "new_build", dst, quiet.append)
    finally:
        Path.rename = real_rename
    assert held(dst) == "new" and listing() == [dst.name] and not refusals[0], listing()
    replace_package(work / "old_build", dst, quiet.append)
    assert held(dst) == "old"
    assert not keep.exists(), "a normal replace made an fm4_leftovers folder"
    # A read-only file put into FM4ever's package by hand (a mod's): the replace goes through (every retry did
    # fail), the file is kept outside the store, nothing is left beside the package
    extra = dst / "Media" / "DLCZips" / "mod_pri_70.zip"
    extra.write_text("a mod's")
    os.chmod(extra, stat.S_IREAD)
    ro = dst / "Media" / "DLCZips" / "40_pri_65.zip"
    os.chmod(ro, stat.S_IREAD)  # one of FM4ever's own read-only too
    replace_package(work / "new_build", dst, quiet.append)
    assert held(dst) == "new" and listing() == [dst.name], listing()
    kept = keep / dst.name / "Media" / "DLCZips" / "mod_pri_70.zip"
    assert kept.read_text() == "a mod's", "the mod's file wasn't kept"
    # Leftovers of an earlier replace that stopped (this package's and another's, both copies there; one only an
    # .fm4old), beside a third-party pack: the leftovers go out of the store, the lone .fm4old is put back, the
    # third-party pack stays as it is
    make(dst.with_name(dst.name + ".fm4old"), "stale")
    other = store / "4d53091054001006"
    make(other, "track")
    make(other.with_name(other.name + ".fm4new"), "half track")
    lone = store / "4d53091048000700.fm4old"
    make(lone, "lone")
    os.chmod(lone / "Media" / "DLCZips" / "40_pri_65.zip", stat.S_IREAD)
    foreign = store / "2A0B0C0D0E0F101112131415161718191A1B1C1D4D"
    make(foreign, "a mod's pack")
    foreign_old = store / "DriftMaster.fm4old"
    make(foreign_old, "not ours")
    # a replace sweeps only its own package's: another's .fm4new / .fm4old may be a replace in progress beside it
    replace_package(work / "old_build", dst, quiet.append)
    assert listing() == sorted([dst.name, other.name, other.name + ".fm4new", lone.name, foreign.name,
                                foreign_old.name]), listing()
    assert held(dst) == "old" and held(keep / f"{dst.name}.fm4old") == "stale"
    # the store-wide sweep (Setup, before its installs start) takes the rest
    sweep_leftovers(store, quiet.append)
    assert listing() == sorted([dst.name, other.name, "4d53091048000700", foreign.name, foreign_old.name]), listing()
    assert held(dst) == "old" and held(other) == "track" and held(store / "4d53091048000700") == "lone"
    assert held(foreign) == "a mod's pack" and held(foreign_old) == "not ours"
    assert held(keep / f"{dst.name}.fm4old") == "stale" and not (keep / f"{other.name}.fm4new").exists()
    # the old copy still held after the swap (its removal fails): moved out, the replace done
    real_remove = remove_tree

    def stuck(path):
        if Path(path).name.endswith(".fm4old"):
            raise PermissionError("a file in it is open (test)")
        return real_remove(path)
    globals()["remove_tree"] = stuck
    try:
        replace_package(work / "new_build", dst, quiet.append)
    finally:
        globals()["remove_tree"] = real_remove
    assert held(dst) == "new" and dst.name + ".fm4old" not in listing(), listing()
    assert held(keep / f"{dst.name}.fm4old-2") == "old"
    _parallel_test(store, work, make, held, listing)
    remove_tree(work)
    print("pack_install self-test: OK")
    return 0


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--self-test":
        sys.exit(_self_test(sys.argv[2]))
    if len(sys.argv) == 3 and sys.argv[1] == "--sweep":
        # FM4ever Setup, before its installs start: every earlier replace's leftovers in the store (its 00000002 folder)
        sweep_leftovers(sys.argv[2])
        sys.exit(0)
    sys.exit("usage: python pack_install.py --self-test <empty folder>\n"
             "       python pack_install.py --sweep <the content store's 00000002 folder>")
