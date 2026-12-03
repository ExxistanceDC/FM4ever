"""Putting a built package into a content
store without ever leaving it half copied.

FM4ever Setup re-converts a ported car, track or arcade car when the player updates it: the new pack is built
first, and only then does it replace the installed one. The installers used to delete the installed package and
copy the new one in its place, so a copy that failed part way (a full drive, a file held open) left neither.
`replace_package` copies the new one beside it first (<name>.fm4new), then swaps the two by renaming and removes
the old one: a failed copy leaves the installed package as it was. The copied bytes are the same as a plain copy.

Stdlib only; used by hzcar.py install (the cars, arcade cars and strings pack) and the track builders' installs
(tracks\\fm3env.py, fm3cut.py, fm1env.py).
"""
import shutil
from pathlib import Path


def replace_package(pkg, dst):
    """Copy the package folder `pkg` to `dst` (the content store's <name> folder), replacing what is there."""
    pkg, dst = Path(pkg), Path(dst)
    new = dst.with_name(dst.name + ".fm4new")
    old = dst.with_name(dst.name + ".fm4old")
    # an earlier replace that stopped between its two renames: the installed package is put back first
    if old.exists() and not dst.exists():
        old.rename(dst)
    for leftover in (new, old):
        if leftover.exists():
            shutil.rmtree(leftover)
    dst.parent.mkdir(parents=True, exist_ok=True)
    try:
        shutil.copytree(pkg, new)
    except BaseException:
        shutil.rmtree(new, ignore_errors=True)
        raise
    try:
        # a file of the installed pack held open (antivirus, the game) fails this first rename: the new copy goes
        # too, so no <name>.fm4new is left in the store, where the game would take it for a pack
        if dst.exists():
            dst.rename(old)
        new.rename(dst)
    except BaseException:
        if old.exists() and not dst.exists():
            old.rename(dst)
        shutil.rmtree(new, ignore_errors=True)
        raise
    if old.exists():
        shutil.rmtree(old)


def _self_test(work):
    """python pack_install.py --self-test <empty folder> (ctest fm4ever_setup_pack_install): a replace keeps the
    installed package when the copy fails, replaces it when it succeeds, and recovers an interrupted swap."""
    import os
    work = Path(work)
    if work.exists():
        shutil.rmtree(work)
    store = work / "00000002"
    dst = store / "4d53091048000614"

    def make(folder, text):
        (folder / "Media" / "DLCZips").mkdir(parents=True)
        (folder / "Media" / "DLCZips" / "40_pri_65.zip").write_text(text)

    def held(folder):
        return (folder / "Media" / "DLCZips" / "40_pri_65.zip").read_text()

    make(work / "old_build", "old")
    make(work / "new_build", "new")
    replace_package(work / "old_build", dst)
    assert held(dst) == "old"
    # a copy that fails part way: the installed package as it was, nothing left beside it
    real = shutil.copytree

    def failing(src, d, *a, **k):
        Path(d).mkdir(parents=True)
        (Path(d) / "part").write_text("half")
        raise OSError("disk full (test)")
    shutil.copytree = failing
    try:
        replace_package(work / "new_build", dst)
        raise AssertionError("the failed copy did not raise")
    except OSError:
        pass
    finally:
        shutil.copytree = real
    assert held(dst) == "old", "the installed package changed on a failed copy"
    assert sorted(os.listdir(store)) == [dst.name], os.listdir(store)
    # a good copy replaces it
    replace_package(work / "new_build", dst)
    assert held(dst) == "new"
    assert sorted(os.listdir(store)) == [dst.name], os.listdir(store)
    # a swap stopped between its renames (the old one renamed aside, the new one not in yet): put back, then replaced
    dst.rename(dst.with_name(dst.name + ".fm4old"))
    make(dst.with_name(dst.name + ".fm4new"), "half")
    replace_package(work / "old_build", dst)
    assert held(dst) == "old" and sorted(os.listdir(store)) == [dst.name], os.listdir(store)
    # the installed package can't be renamed aside (a file in it held open): it stays, and no new copy is left
    real_rename = Path.rename

    def held_open(self, target):
        if Path(self) == dst:
            raise PermissionError("a file in it is open (test)")
        return real_rename(self, target)
    Path.rename = held_open
    try:
        replace_package(work / "new_build", dst)
        raise AssertionError("the failed rename did not raise")
    except PermissionError:
        pass
    finally:
        Path.rename = real_rename
    assert held(dst) == "old", "the installed package changed when it couldn't be renamed aside"
    assert sorted(os.listdir(store)) == [dst.name], os.listdir(store)
    shutil.rmtree(work)
    print("pack_install self-test: OK")
    return 0


if __name__ == "__main__":
    import sys
    if len(sys.argv) == 3 and sys.argv[1] == "--self-test":
        sys.exit(_self_test(sys.argv[2]))
    sys.exit("usage: python pack_install.py --self-test <empty folder>")
