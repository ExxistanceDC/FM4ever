"""Which of FM4's own files a conversion reads, for FM4ever Setup: when a car or a track doesn't convert, Setup
checks the files it read against FM4's own (setup\\core\\src\\fm4_files.cpp) and says which one is missing or changed.

Loaded by fzip.py, which every converter imports, and only when Setup sets FM4_READS; a run without it is untouched.

    FM4_READS         the folder for the lists: <FM4_READS>\\<name>\\<pid>.txt, one "<place>\\t<path>" line per file, added as
                      the file is first looked at (a converter that crashes leaves its list)
    FM4_READS_NAME    <name>: the car or track being made, or "shared" (not set) for what they have in common
    FM4_READS_GAME    the installed Disc 1   (place "game"; also as the staging's link to it, FM4_DATA\\extracted\\disc1)
    FM4_READS_UPDATE  the installed title update   (place "update")
    FM4_READS_STORE   the content store's 00000002 folder   (place "store": the path starts with the package's name)

A file counts when it is opened, connected to as a database, copied, or looked for (os.stat and the os.path.exists family:
a file that isn't there is never opened). Recording only: nothing the converters do or write changes. Stdlib only.
"""
import os
import sys

SHARED = "shared"

_folder = os.environ.get("FM4_READS")
_roots = []        # (place, folder as compared, its length)
_out = None        # the list being written
_name = None
_asked = set()     # paths as the converters gave them, already looked at (for the list being written)
_seen = set()      # files already in it


def _plain(p):
    """An absolute path without the \\\\?\\ prefix, in its own case."""
    if p.startswith("\\\\?\\"):
        p = "\\\\" + p[8:] if p[4:8].upper() == "UNC\\" else p[4:]
    return os.path.abspath(p)


def _note(p):
    if type(p) is not str:
        if p is None or isinstance(p, int):
            return
        try:
            p = os.fsdecode(p)
        except TypeError:
            return
    if p in _asked:
        return
    _asked.add(p)
    if p.startswith("file:"):        # an SQLite address: file:<path>?<options>
        from urllib.parse import unquote
        p = unquote(p[5:].split("?", 1)[0])
        if p.startswith("/") and p[2:3] == ":":
            p = p[1:]
    try:
        full = _plain(p)
    except (OSError, ValueError):
        return
    low = os.path.normcase(full)
    for place, root, n in _roots:
        if low.startswith(root):
            line = place + "\t" + full[n:].replace(os.sep, "/")
            if line not in _seen:
                _seen.add(line)
                _out.write(line + "\n")
            return


def _hook(event, args):
    if event == "open":
        _note(args[0])
    elif event == "sqlite3.connect" or event == "shutil.copyfile":
        _note(args[0])


def _open(name):
    global _out, _name
    if name == _name:
        return
    d = os.path.join(_folder, name)
    os.makedirs(d, exist_ok=True)
    new = open(os.path.join(d, f"{os.getpid()}.txt"), "a", encoding="utf-8", errors="surrogatepass", newline="\n",
               buffering=1)
    if _out is not None:
        _out.close()
    _out, _name = new, name
    _asked.clear()
    _seen.clear()


def begin(name):
    """The files read from here on, by this process and the ones it starts, are the car's or track's `name`."""
    if _folder:
        os.environ["FM4_READS_NAME"] = name
        _open(name)


def _start():
    places = [("game", os.environ.get("FM4_READS_GAME")), ("update", os.environ.get("FM4_READS_UPDATE")),
              ("store", os.environ.get("FM4_READS_STORE"))]
    if os.environ.get("FM4_DATA"):
        places.append(("game", os.path.join(os.environ["FM4_DATA"], "extracted", "disc1")))
    for place, folder in places:
        if folder:
            root = os.path.normcase(_plain(folder)).rstrip("\\/") + os.sep
            _roots.append((place, root, len(root)))
    _open(os.environ.get("FM4_READS_NAME") or SHARED)
    sys.addaudithook(_hook)

    def probe(mod, name):
        f = getattr(mod, name)

        def looked(path, *a, **k):
            _note(path)
            return f(path, *a, **k)
        looked.__name__ = name
        setattr(mod, name, looked)
    probe(os, "stat")
    for n in ("exists", "isfile", "getsize"):
        probe(os.path, n)


if _folder:
    try:
        _start()
    except OSError as e:
        print(f"fm4reads: no list of the FM4 files read: {e}")
        _folder = None
