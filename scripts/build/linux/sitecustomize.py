"""Windows' file names on Linux: a name that differs only in case finds the file (on a Steam Deck).

FM4ever's converters were written on Windows, where `media/db/gamedb.slt` opens FM4's `Media/db/gamedb.slt`; on
Linux the same scripts stopped at the first such name (the strings step: FM4's StringTables; FM3's tracks: FM4's
database and CrownJewel's bin.zip). Packaged as sitecustomize.py in the Linux Python's site-packages
(stage_linux_setup.py --site-file), so Python loads it at every start: setup's converters, their worker processes
and every script they run.

Only a failed call is looked at again: open / stat / listdir ... are tried with the name as given first, and only when
that raises FileNotFoundError (or NotADirectoryError) is the path resolved one folder at a time, ignoring case, and
the call tried once more. A name that is right costs nothing more; a wrong one costs a cached folder listing
(refreshed when the folder's modification time changes). Two names that differ only in case in one folder (which
Windows can't have): the exact one wins, else the first in sorted order. Writes resolve the folders above a new file,
not its own name. Python's own files (sys.prefix), /proc, /sys and /dev are left alone. FM4EVER_CASEFOLD=0 turns it
off. Windows never loads it (the Windows bundle has no such file, and it does nothing there).
"""
import builtins
import io
import os
import sys


def _install():
    if sys.platform == "win32" or os.environ.get("FM4EVER_CASEFOLD") == "0":
        return
    _stat, _lstat, _listdir, _scandir = os.stat, os.lstat, os.listdir, os.scandir
    _open, _os_open = io.open, os.open
    skip = tuple(p.rstrip("/") + "/" for p in {sys.prefix, sys.base_prefix, "/proc", "/sys", "/dev"} if p)
    cache = {}  # folder -> (its st_mtime_ns, {lower-case name: name})
    missing = (FileNotFoundError, NotADirectoryError)

    def names(folder):
        try:
            m = _stat(folder).st_mtime_ns
        except OSError:
            return None
        hit = cache.get(folder)
        if hit and hit[0] == m:
            return hit[1]
        try:
            listing = sorted(_listdir(folder))
        except OSError:
            return None
        low = {}
        for n in listing:
            low.setdefault(n.lower(), n)
        cache[folder] = (m, low)
        return low

    def fold(path, keep_last=False):
        """The path with each part as it is on disk, or None (nothing to change, or not found ignoring case)."""
        if isinstance(path, int):
            return None
        try:
            p = os.fspath(path)
        except TypeError:
            return None
        if not isinstance(p, str) or not p:
            return None
        a = os.path.abspath(p)
        if a.startswith(skip):
            return None
        parts = a.split("/")[1:]
        cur, changed = "", False
        for i, part in enumerate(parts):
            nxt = cur + "/" + part
            if part in ("", ".", ".."):
                cur = nxt
                continue
            last = i == len(parts) - 1
            try:
                _stat(nxt)
                cur = nxt
                continue
            except OSError:
                pass
            if last and keep_last:
                cur = nxt
                break
            low = names(cur or "/")
            real = low.get(part.lower()) if low else None
            if real is None or real == part:
                return None
            cur, changed = cur + "/" + real, True
        return cur if changed else None

    def retry(fn, keep_last=False, argn=0):
        def wrapped(*args, **kwargs):
            try:
                return fn(*args, **kwargs)
            except missing:
                if len(args) <= argn or kwargs.get("dir_fd") is not None:  # relative to an open folder: as given
                    raise
                f = fold(args[argn], keep_last)
                if f is None:
                    raise
                args = args[:argn] + (f,) + args[argn + 1:]
                return fn(*args, **kwargs)
        wrapped.__wrapped__ = fn
        wrapped.__name__ = getattr(fn, "__name__", "wrapped")
        wrapped.__doc__ = getattr(fn, "__doc__", None)
        return wrapped

    def writes(mode):
        return any(c in mode for c in "wax+")

    def open_(file, mode="r", *args, **kwargs):
        try:
            return _open(file, mode, *args, **kwargs)
        except missing:
            f = fold(file, keep_last=writes(mode if isinstance(mode, str) else "r"))
            if f is None:
                raise
            return _open(f, mode, *args, **kwargs)
    open_.__wrapped__ = _open
    open_.__doc__ = _open.__doc__

    def os_open(path, flags, *args, **kwargs):
        try:
            return _os_open(path, flags, *args, **kwargs)
        except missing:
            if kwargs.get("dir_fd") is not None:  # relative to an open folder: as given
                raise
            f = fold(path, keep_last=bool(flags & os.O_CREAT))
            if f is None:
                raise
            return _os_open(f, flags, *args, **kwargs)

    def listdir(path="."):
        try:
            return _listdir(path)
        except missing:
            f = fold(path)
            if f is None:
                raise
            return _listdir(f)

    def scandir(path="."):
        try:
            return _scandir(path)
        except missing:
            f = fold(path)
            if f is None:
                raise
            return _scandir(f)

    builtins.open = io.open = open_
    os.open = os_open
    os.stat, os.lstat = retry(_stat), retry(_lstat)
    os.listdir, os.scandir = listdir, scandir
    for name in ("access", "chmod", "utime", "readlink", "remove", "unlink", "rmdir", "truncate"):
        if hasattr(os, name):
            setattr(os, name, retry(getattr(os, name)))
    os.mkdir = retry(os.mkdir, keep_last=True)
    def two_paths(fn):
        """rename / replace / link: the source found ignoring case, the target's folders too (not its own name)."""
        def wrapped(src, dst, *args, **kwargs):
            try:
                return fn(src, dst, *args, **kwargs)
            except missing:
                if kwargs.get("src_dir_fd") is not None or kwargs.get("dst_dir_fd") is not None:
                    raise
                s, d = fold(src), fold(dst, keep_last=True)
                if s is None and d is None:
                    raise
                return fn(s or src, d or dst, *args, **kwargs)
        wrapped.__wrapped__ = fn
        return wrapped

    for name in ("rename", "replace", "link"):  # (not symlink: its first path is the link's text, kept as given)
        if hasattr(os, name):
            setattr(os, name, two_paths(getattr(os, name)))
    try:
        import sqlite3
    except ImportError:
        return
    _connect = sqlite3.connect

    def connect(database, *args, **kwargs):
        try:
            return _connect(database, *args, **kwargs)
        except sqlite3.OperationalError:
            uri = kwargs.get("uri") or (len(args) >= 6 and args[5])
            db = os.fspath(database) if not isinstance(database, (bytes, int)) else database
            if not isinstance(db, str):
                raise
            if uri and db.startswith("file:"):
                path, q, query = db[5:].partition("?")
                f = fold(path)
                if f is None:
                    raise
                return _connect("file:" + f + q + query, *args, **kwargs)
            f = fold(db)
            if f is None:
                raise
            return _connect(f, *args, **kwargs)
    connect.__wrapped__ = _connect
    sqlite3.connect = connect


_install()
del _install
