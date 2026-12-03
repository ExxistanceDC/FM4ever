"""Unpacks SteamOS / Arch Linux packages (.pkg.tar.zst) into a cross-compiling sysroot.

Install-Toolchain.ps1 downloads the packages named in toolchain.json (kind "sysroot") and runs this:

  python -I linux_sysroot.py --out Tools\\linux-sysroot pkg.tar.zst...

Only what a cross build reads is kept: headers, the C runtime objects, shared libraries, the few small
static archives glibc's linker scripts name, GCC's crt objects and libgcc, and pkg-config files.
Programs, locales, documentation, plug-in modules and large static libraries are left out.

Windows cannot make symbolic links without administrator rights, so every kept link becomes a copy of
the file it points to. CMake's REALPATH then no longer reveals a library's soname, which SDL3 reads to
dlopen its X11 and audio libraries; sonames.cmake therefore names, for those libraries, the file named
after the soname (read from the ELF's DT_SONAME), for the toolchain file to preset.

Needs the 'zstandard' module (Tools\\py). Writes manifest.txt (every kept file) for a size check.
"""
import argparse
import io
import os
import pathlib
import posixpath
import shutil
import struct
import sys
import tarfile

import zstandard

# Libraries SDL3 dlopens by soname (sdlchecks.cmake FindLibraryAndSONAME); cache variable = upper name.
SDL_DYNAMIC = ['X11', 'Xext', 'Xcursor', 'Xi', 'Xfixes', 'Xrandr', 'Xrender', 'Xss', 'Xtst', 'asound', 'pulse',
               'pipewire-0.3', 'udev']

GCC_LIBS_KEEP = ('libstdc++.so', 'libgcc_s.so', 'libatomic.so')
SMALL_ARCHIVE = 1 << 20


def keep(path, size):
    """Whether a regular file of a package goes into the sysroot."""
    p = path
    if p.startswith('usr/include/'):
        return True
    if p.startswith(('usr/lib/pkgconfig/', 'usr/share/pkgconfig/')):
        return p.endswith('.pc')
    if p.startswith('usr/lib/dbus-1.0/include/'):
        return True
    if p.startswith('usr/lib/gcc/'):
        # usr/lib/gcc/<triple>/<version>/<file>: the crt objects and libgcc only.
        parts = p.split('/')
        if len(parts) != 6:
            return False
        name = parts[5]
        return name.endswith('.o') or name in ('libgcc.a', 'libgcc_eh.a')
    if p.startswith('usr/lib/') and p.count('/') == 2:
        name = p[len('usr/lib/'):]
        if name.endswith('.o') or name.startswith('ld-linux'):
            return True
        if name.endswith('.a'):
            return size <= SMALL_ARCHIVE and name != 'libc.a'
        if '.so' in name and name.startswith('lib'):
            if name.startswith(('libstdc++', 'libgcc_s', 'libatomic')):
                return name.startswith(GCC_LIBS_KEEP)
            # GCC's other run-time libraries (Fortran, Go, D, sanitizers, OpenMP...) and compiler plug-ins.
            base = name.split('.so')[0]
            return base not in ('libgfortran', 'libgo', 'libgphobos', 'libgdruntime', 'libasan', 'libtsan',
                                'liblsan', 'libubsan', 'libhwasan', 'libgomp', 'libitm', 'libobjc',
                                'libquadmath', 'libgccjit', 'liblto_plugin', 'libcc1', 'libm2pim', 'libm2iso',
                                'libm2log', 'libm2cor', 'libm2min', 'libgm2', 'libgcobol', 'libstdc++exp')
    return False


def read_members(pkg):
    with open(pkg, 'rb') as f:
        data = zstandard.ZstdDecompressor().stream_reader(f).read()
    tar = tarfile.open(fileobj=io.BytesIO(data), mode='r:')
    return tar, {(m.name[2:] if m.name.startswith('./') else m.name): m for m in tar.getmembers()}


def resolve(members, name, depth=0):
    """The regular-file member a (chain of) symbolic link(s) ends at, inside one package."""
    m = members.get(name)
    if m is None or depth > 16:
        return None
    if m.issym():
        target = m.linkname
        target = posixpath.normpath(target.lstrip('/') if target.startswith('/')
                                    else posixpath.join(posixpath.dirname(name), target))
        return resolve(members, target, depth + 1)
    return m if m.isfile() else None


def elf_soname(path):
    """DT_SONAME of a 64-bit little-endian ELF shared object, or None."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:4] != b'\x7fELF' or data[4] != 2 or data[5] != 1:
        return None
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize) for i in range(shnum)]
    for s in sections:
        if s[1] != 6:  # SHT_DYNAMIC
            continue
        strtab = sections[s[6]]
        for off in range(s[4], s[4] + s[5], 16):
            tag, val = struct.unpack_from('<qQ', data, off)
            if tag == 0:
                break
            if tag == 14:  # DT_SONAME
                start = strtab[4] + val
                return data[start:data.index(b'\0', start)].decode()
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', required=True)
    ap.add_argument('packages', nargs='+')
    a = ap.parse_args()
    out = pathlib.Path(a.out)
    if out.exists():
        sys.exit(f'linux_sysroot: {out} exists; the installer removes it first')
    kept = []
    for pkg in a.packages:
        tar, members = read_members(pkg)
        count = 0
        for name, m in sorted(members.items()):
            if name.startswith('.') or not (m.isfile() or m.issym()):
                continue
            src = resolve(members, name) if m.issym() else m
            if src is None or not keep(name, src.size):
                continue
            dest = out / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            with tar.extractfile(src) as fsrc, open(dest, 'wb') as fdst:
                shutil.copyfileobj(fsrc, fdst)
            kept.append((name, src.size))
            count += 1
        print(f'  {pathlib.Path(pkg).name}: {count} files')
    # Presets for SDL3's soname lookup (see the module comment).
    lines = ['# Written by bootstrap/linux_sysroot.py: SDL3 dlopens these by soname; the sysroot has no',
             '# symbolic links, so the file named after each soname is named here (sdlchecks.cmake).']
    for lib in SDL_DYNAMIC:
        dev = out / 'usr' / 'lib' / f'lib{lib}.so'
        soname = elf_soname(dev) if dev.exists() else None
        if not soname or not (dev.parent / soname).exists():
            sys.exit(f'linux_sysroot: no soname file for lib{lib}.so')
        var = lib.upper().replace('-', '_') + '_LIB'
        lines.append(f'set({var} "${{FM4_LINUX_SYSROOT}}/usr/lib/{soname}" CACHE FILEPATH "")')
    (out / 'sonames.cmake').write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
    total = sum(s for _, s in kept)
    (out / 'manifest.txt').write_text(''.join(f'{s}\t{n}\n' for n, s in kept), encoding='utf-8', newline='\n')
    print(f'linux_sysroot: {len(kept)} files, {total / 2**20:.0f} MB in {out}')


if __name__ == '__main__':
    main()
