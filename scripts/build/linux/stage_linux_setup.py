"""Packs FM4ever's Linux program folder with setup (scripts\\build\\linux\\Build-LinuxSetup.ps1; the release's
Linux package).

    python stage_linux_setup.py --dir <staged folder> --out <file.tar.gz | file.tar | file.zip | -> [--top <name>]
        [--python-tar <python-build-standalone install_only .tar.gz>] [--wheel <file.whl> ...]
        [--appimage-icon <png>] [--manifest <file.json>] [--site-file <file.py> ...]
        [--extra <path in the folder>=<file> ...] [--entries <file.json>]

The staged folder (Windows has no execute bit) gets its Linux file modes here: the programs (FM4ever,
FM4ever-Setup, fm4ever_setup_tests, everything in gamebuild/bin/), the shell scripts and the shared objects are
0755, everything else 0644, folders 0755. --python-tar adds that archive's python/ tree as python/ with its own
modes, which Windows could not unpack; each --wheel is unpacked into python/lib/python<version>/site-packages/, and
each --site-file goes there under its own name (sitecustomize.py: the converters' case folding, which Python loads at
every start). Empty folders are kept (not in a zip, which has no folder entries).

No symbolic links: the update's list, its zip and its swap carry none. python-build-standalone's are
left out with what nothing of FM4ever's uses (share/terminfo/, which also has names differing only
in case, share/man/, lib/pkgconfig/, and the other links in bin/ and lib/), and python/bin/python3
is the interpreter itself (python3.13 under the name setup runs, setup\\core\\src\\convert.cpp).

--out ending in .tar: not compressed; .zip: the release's zip (deflate, each file's mode in its attributes, so unzip on
Linux gives runnable files; the folder entries left out, as setup refuses them); --out -: a tar to stdout (the
AppImage's, piped into tar2sqfs, which makes its squashfs). --appimage-icon adds the AppImage's own files at the top:
AppRun (a link to FM4ever-Setup, which copies the program out of the image and starts it), the icon as fm4ever.png and
.DirIcon, and fm4ever-setup.desktop (what the AppImage tools read). --extra adds a file at that path (the release's
release.json and release.json.sig). --manifest writes what went in, for check_appimage.py: each entry's kind, mode, and
a file's SHA-256 or a link's target. --entries writes the program's files for the release's list (path, size, SHA-256,
exec), the AppImage's own files and the --extra ones left out. Stdlib only.
"""
import argparse
import hashlib
import io
import json
import pathlib
import re
import stat
import sys
import tarfile
import time
import zipfile

EXECUTABLES = {'FM4ever', 'FM4ever-Setup', 'fm4ever_setup_tests'}
# python-build-standalone's parts the package leaves out, and its one rename.
PYTHON_LEFT_OUT = ('python/share/terminfo/', 'python/share/man/', 'python/lib/pkgconfig/')
PYTHON_RENAMED = {'python/bin/python3.13': 'python/bin/python3'}


def mode_of(rel):
    parts = rel.split('/')
    name = parts[-1]
    if name in EXECUTABLES or name.endswith('.sh') or name.endswith('.so') or '.so.' in name:
        return 0o755
    if len(parts) >= 3 and parts[0] == 'gamebuild' and parts[1] == 'bin':
        return 0o755
    return 0o644


class Item:
    """One entry of the program folder: kind 'd', 'f' or 'l', its mode, a file's bytes (read by open()) or a link's
    target. app: the AppImage's own top file. extra: an --extra file."""
    def __init__(self, rel, kind, mode, opener=None, size=0, link='', app=False, extra=False):
        self.rel, self.kind, self.mode, self.opener, self.size, self.link = rel, kind, mode, opener, size, link
        self.app, self.extra = app, extra


def items(a):
    src = pathlib.Path(a.dir)
    now_items = []
    if a.appimage_icon:
        for name, target in (('AppRun', 'FM4ever-Setup'), ('.DirIcon', 'fm4ever.png')):
            now_items.append(Item(name, 'l', 0o777, link=target, app=True))
        icon = pathlib.Path(a.appimage_icon).read_bytes()
        now_items.append(Item('fm4ever.png', 'f', 0o644, lambda b=icon: io.BytesIO(b), len(icon), app=True))
        desktop = ('[Desktop Entry]\nType=Application\nName=FM4ever Setup\nExec=FM4ever-Setup\nIcon=fm4ever\n'
                   'Categories=Game;\nTerminal=false\n').encode()
        now_items.append(Item('fm4ever-setup.desktop', 'f', 0o644, lambda b=desktop: io.BytesIO(b), len(desktop), app=True))
    yield from now_items
    for path in sorted(src.rglob('*')):
        rel = path.relative_to(src).as_posix()
        if path.is_dir():
            yield Item(rel, 'd', 0o755)
        else:
            yield Item(rel, 'f', mode_of(rel), lambda p=path: open(p, 'rb'), path.stat().st_size)
    for spec in a.extra:
        rel, _, file = spec.partition('=')
        data = pathlib.Path(file).read_bytes()
        yield Item(rel, 'f', 0o644, lambda b=data: io.BytesIO(b), len(data), extra=True)
    site = None
    if a.python_tar:
        with tarfile.open(a.python_tar, 'r:gz') as py:
            for m in py:
                if not (m.name == 'python' or m.name.startswith('python/')):
                    continue
                if '..' in pathlib.PurePosixPath(m.name).parts:
                    sys.exit(f'stage_linux_setup: refused {m.name}')
                found = re.match(r'python/lib/(python3\.\d+)/', m.name)
                if found:
                    site = f'python/lib/{found.group(1)}/site-packages'
                if m.issym() or m.islnk() or any(m.name.startswith(p) or m.name + '/' == p for p in PYTHON_LEFT_OUT):
                    continue
                rel = PYTHON_RENAMED.get(m.name, m.name)
                if m.isdir():
                    yield Item(rel, 'd', m.mode & 0o7777)
                elif m.isfile():
                    data = py.extractfile(m).read()
                    yield Item(rel, 'f', m.mode & 0o7777, lambda b=data: io.BytesIO(b), len(data))
    for whl in a.wheel:
        if not site:
            sys.exit('stage_linux_setup: a wheel needs --python-tar (its site-packages)')
        with zipfile.ZipFile(whl) as z:
            # (tar makes a file's folders as it unpacks it: no folder entries needed)
            for info in z.infolist():
                name = info.filename
                if name.endswith('/') or '..' in pathlib.PurePosixPath(name).parts:
                    continue
                rel = f'{site}/{name}'
                data = z.read(info)
                yield Item(rel, 'f', mode_of(rel), lambda b=data: io.BytesIO(b), len(data))
    for extra in a.site_file:
        if not site:
            sys.exit('stage_linux_setup: --site-file needs --python-tar (its site-packages)')
        data = pathlib.Path(extra).read_bytes()
        rel = f'{site}/{pathlib.Path(extra).name}'
        yield Item(rel, 'f', mode_of(rel), lambda b=data: io.BytesIO(b), len(data))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--dir', required=True)
    ap.add_argument('--out')
    ap.add_argument('--top', default='')
    ap.add_argument('--python-tar')
    ap.add_argument('--wheel', action='append', default=[])
    ap.add_argument('--appimage-icon')
    ap.add_argument('--manifest')
    ap.add_argument('--site-file', action='append', default=[])
    ap.add_argument('--extra', action='append', default=[])
    ap.add_argument('--entries')
    a = ap.parse_args()
    if not a.out and not a.entries:
        sys.exit('stage_linux_setup: --out or --entries')
    for spec in a.extra:
        if '=' not in spec:
            sys.exit(f'stage_linux_setup: --extra {spec}: <path>=<file>')
    manifest = {}
    entries = []
    top = a.top or pathlib.Path(a.dir).name
    now = int(time.time())
    files = 0

    out = a.out or ''
    tar = zf = None
    if out == '-':
        tar = tarfile.open(fileobj=sys.stdout.buffer, mode='w|')
    elif out.lower().endswith('.tar'):
        tar = tarfile.open(out, 'w')
    elif out.lower().endswith('.zip'):
        zf = zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, compresslevel=6)
    elif out.lower().endswith('.tar.gz'):
        tar = tarfile.open(out, 'w:gz', compresslevel=6)
    elif out:
        sys.exit(f'stage_linux_setup: --out {out}: a .tar.gz, .tar, .zip or -')
    if tar:
        ti = tarfile.TarInfo(top)
        ti.mtime, ti.uname, ti.gname, ti.type, ti.mode = now, '', '', tarfile.DIRTYPE, 0o755
        tar.addfile(ti)
    seen = set()
    try:
        for it in items(a):
            if it.rel in seen:
                sys.exit(f'stage_linux_setup: {it.rel} twice')
            seen.add(it.rel)
            digest = ''
            data = None
            if it.kind == 'f':
                with it.opener() as f:
                    data = f.read()
                if len(data) != it.size:
                    sys.exit(f'stage_linux_setup: {it.rel} changed while packing')
                digest = hashlib.sha256(data).hexdigest()
                files += 1
            manifest[it.rel] = [it.kind, it.mode, digest if it.kind == 'f' else it.link]
            if it.kind == 'f' and not it.app and not it.extra:
                entries.append({'path': it.rel, 'size': it.size, 'sha256': digest, 'exec': bool(it.mode & 0o111)})
            if tar:
                ti = tarfile.TarInfo(f'{top}/{it.rel}')
                ti.mtime, ti.uname, ti.gname, ti.mode = now, '', '', it.mode
                ti.type = {'d': tarfile.DIRTYPE, 'f': tarfile.REGTYPE, 'l': tarfile.SYMTYPE}[it.kind]
                if it.kind == 'l':
                    ti.linkname = it.link
                if it.kind == 'f':
                    ti.size = it.size
                    tar.addfile(ti, io.BytesIO(data))
                else:
                    tar.addfile(ti)
            if zf and it.kind == 'f' and not it.app:
                zi = zipfile.ZipInfo(f'{top}/{it.rel}', time.localtime(now)[:6])
                zi.create_system = 3
                zi.external_attr = (stat.S_IFREG | it.mode) << 16
                zi.compress_type = zipfile.ZIP_DEFLATED
                zf.writestr(zi, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
            elif zf and it.kind == 'l' and not it.app:
                sys.exit(f'stage_linux_setup: {it.rel} is a link, which the release zip can\'t hold')
    finally:
        if tar:
            tar.close()
        if zf:
            zf.close()
    if a.manifest:
        pathlib.Path(a.manifest).write_text(json.dumps(manifest, indent=0, sort_keys=True), encoding='utf-8')
    if a.entries:
        entries.sort(key=lambda e: e['path'])
        pathlib.Path(a.entries).write_text(json.dumps(entries, indent=0), encoding='utf-8')
    if out == '-':
        print(f'stage_linux_setup: {files} files, to stdout', file=sys.stderr)
    elif out:
        size = pathlib.Path(out).stat().st_size
        print(f'stage_linux_setup: {files} files, {size / 2**20:.0f} MB: {out}')
    else:
        print(f'stage_linux_setup: {len(entries)} files listed: {a.entries}')


if __name__ == '__main__':
    main()
