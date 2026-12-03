"""Unpacks a few members of a big tar or zip archive (bootstrap\\Install-Toolchain.ps1, kind "archive-members").

    python archive_members.py <archive.tar.xz|.tar.gz|.zip> <dest folder> <member> [<member> ...]

A member is a path below the archive's single top folder (e.g. bin/clang-22); one ending in / is a folder,
taken whole. Regular files only (a symbolic link in the archive is named and skipped: Windows makes none
without administrator rights). Fails when a member is not in the archive. Stdlib only.
"""
import pathlib
import sys
import tarfile
import zipfile


def entries(archive):
    """(name, is_dir, is_file, opener) for each entry of a tar or zip archive, in archive order."""
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            for info in z.infolist():
                yield info.filename, info.is_dir(), not info.is_dir(), (lambda i=info: z.open(i))
    else:
        with tarfile.open(archive, 'r:*') as tar:
            for m in tar:
                yield m.name, m.isdir(), m.isfile(), (lambda m=m: tar.extractfile(m))


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    archive, dest = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    members = sys.argv[3:]
    found = set()
    count = 0
    for name, is_dir, is_file, opener in entries(archive):
        rel = name.split('/', 1)[1] if '/' in name else ''
        hit = next((w for w in members if rel == w or (w.endswith('/') and rel.startswith(w))), None)
        if hit is None or not rel:
            continue
        found.add(hit)
        if is_dir:
            continue
        if not is_file:
            print(f'archive_members: {rel} is not a regular file, skipped')
            continue
        out = dest.joinpath(*rel.split('/'))
        if '..' in pathlib.PurePosixPath(rel).parts:
            sys.exit(f'archive_members: refused {rel}')
        out.parent.mkdir(parents=True, exist_ok=True)
        with opener() as src, open(out, 'wb') as dst:
            while True:
                block = src.read(1 << 20)
                if not block:
                    break
                dst.write(block)
        count += 1
    missing = [w for w in members if w not in found]
    if missing:
        sys.exit('archive_members: not in the archive: ' + ', '.join(missing))
    size = sum(p.stat().st_size for p in dest.rglob('*') if p.is_file())
    print(f'archive_members: {count} files, {size / 2**20:.0f} MB into {dest}')


if __name__ == '__main__':
    main()
