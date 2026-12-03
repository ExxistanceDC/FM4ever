"""Packs the Linux build's program folder as a .tar.gz with Linux file modes.

Windows has no execute bit, so the tarball gets it here: FM4ever and *.sh are 0755, everything else 0644,
folders 0755. Empty folders (game/, update/) are kept. Stdlib only.

  python pack_linux.py <program folder> <out.tar.gz>
"""
import pathlib
import sys
import tarfile
import time


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src = pathlib.Path(sys.argv[1])
    out = pathlib.Path(sys.argv[2])
    top = src.name
    now = int(time.time())

    def info(path, rel):
        ti = tarfile.TarInfo(f'{top}/{rel}' if rel else top)
        ti.mtime = now
        ti.uname = ti.gname = ''
        if path.is_dir():
            ti.type = tarfile.DIRTYPE
            ti.mode = 0o755
        else:
            ti.size = path.stat().st_size
            ti.mode = 0o755 if path.name == 'FM4ever' or path.suffix == '.sh' else 0o644
        return ti

    count = 0
    with tarfile.open(out, 'w:gz', compresslevel=6) as tar:
        tar.addfile(info(src, ''))
        for path in sorted(src.rglob('*')):
            rel = path.relative_to(src).as_posix()
            ti = info(path, rel)
            if path.is_dir():
                tar.addfile(ti)
            else:
                with open(path, 'rb') as f:
                    tar.addfile(ti, f)
                count += 1
    print(f'pack_linux: {count} files, {out.stat().st_size / 2**20:.0f} MB: {out}')


if __name__ == '__main__':
    main()
