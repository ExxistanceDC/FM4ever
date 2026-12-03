"""Checks FM4ever-Setup-x86_64.AppImage against what went into it (Build-LinuxSetup.ps1).

    python check_appimage.py --appimage <file> --runtime <runtime-x86_64> --sqfs <the squashfs tar2sqfs wrote>
        --manifest <stage_linux_setup.py's --manifest> --sevenzip <7z.exe>

  1. The file is the runtime, byte for byte, then the squashfs, byte for byte; the runtime's ELF ends exactly where the
     squashfs starts (the offset the runtime computes: the end of its section header table or of its last section),
     and the squashfs there is zstd-compressed.
  2. 7-Zip, an implementation apart from the writer's, reads the squashfs: every entry of the manifest is there with
     its kind and mode, every file with the same SHA-256, every link with the same target (7-Zip gives a link's target
     as its contents); nothing else is there but folders tar2sqfs made for the wheels' files (0755).
The files come out of one 7-Zip stream (x -so), split by the listing's sizes, and are hashed as they come: one pass,
no copy on disk. Stdlib only. Exit 1 on any difference.

    python check_appimage.py --appimage <file> --list <release.json> --list-sig <release.json.sig> --sevenzip <7z.exe>
        --work <folder>

  A published AppImage against its release's list: every listed file in it with the
  listed SHA-256 and an execute bit as the list's exec says, the list and its signature byte for byte, nothing else
  but folders and the AppImage's own top files. The squashfs is copied out of the AppImage into --work for 7-Zip and
  removed after.
"""
import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys


def elf_end(data):
    if data[:4] != b'\x7fELF' or data[4] != 2:
        sys.exit('check_appimage: the runtime is not a 64-bit ELF')
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3A)
    end = shoff + shentsize * shnum
    for i in range(shnum):
        off = shoff + i * shentsize
        sh_type, = struct.unpack_from('<I', data, off + 4)
        sh_offset, sh_size = struct.unpack_from('<QQ', data, off + 0x18)
        if sh_type != 8:  # SHT_NOBITS takes no room in the file
            end = max(end, sh_offset + sh_size)
    return end


def mode_bits(text):
    """'-rwxr-xr-x' -> ('f', 0o755); 'l...' a link, 'd...' a folder."""
    kind = {'-': 'f', 'l': 'l', 'd': 'd'}.get(text[0], '?')
    bits = 0
    for i, c in enumerate(text[1:10]):
        if c != '-':
            bits |= 1 << (8 - i)
    return kind, bits


def read_image(sevenzip, sqfs, problems):
    """7-Zip's listing and unpack of a squashfs: {path: [kind, mode bits, SHA-256 or a link's target]}."""
    r = subprocess.run([sevenzip, 'l', '-slt', sqfs], capture_output=True, text=True, encoding='utf-8')
    if r.returncode != 0:
        sys.exit('check_appimage: 7-Zip could not list the squashfs')
    listing, cur, started = [], {}, False
    for line in r.stdout.splitlines():
        if line.startswith('----------'):
            started = True
            continue
        if not started:
            continue
        if not line.strip():
            if cur:
                listing.append(cur)
            cur = {}
            continue
        k, _, v = line.partition(' = ')
        cur[k] = v
    if cur:
        listing.append(cur)
    have = {}
    order = []
    for e in listing:
        rel = e['Path'].replace('\\', '/')
        kind, bits = mode_bits(e.get('Mode', '?'))
        have[rel] = [kind, bits]
        if e.get('Folder') != '+':
            order.append((rel, int(e['Size'] or 0)))
    p = subprocess.Popen([sevenzip, 'x', '-so', sqfs], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    for rel, size in order:
        h = hashlib.sha256()
        left = size
        link = b''
        while left:
            chunk = p.stdout.read(min(left, 1 << 22))
            if not chunk:
                break
            h.update(chunk)
            if have[rel][0] == 'l':
                link += chunk
            left -= len(chunk)
        if left:
            problems.append(f'7-Zip\'s stream ended inside {rel}')
            break
        have[rel].append(link.decode('utf-8', 'replace') if have[rel][0] == 'l' else h.hexdigest())
    rest = p.stdout.read()
    p.wait()
    if rest:
        problems.append(f'{len(rest)} bytes more in 7-Zip\'s stream than its listing has')
    return have


APPIMAGE_ONLY = {'AppRun', '.DirIcon', 'fm4ever.png', 'fm4ever-setup.desktop'}


def check_against_list(a):
    """--list: a published AppImage against its release's list. The squashfs after the
    runtime (where the runtime finds it) holds every listed file with its SHA-256 and an execute bit as its exec says,
    the list and its signature byte for byte, and nothing else but folders and the AppImage's own top files."""
    problems = []
    with open(a.appimage, 'rb') as f:
        head = f.read(16 << 20)
    if head[8:11] != b'AI\x02':
        problems.append('no AppImage type-2 mark')
    offset = elf_end(head)
    sqfs = os.path.join(a.work, 'appimage-check.sqfs')
    with open(a.appimage, 'rb') as img, open(sqfs, 'wb') as out:
        img.seek(offset)
        while True:
            x = img.read(1 << 22)
            if not x:
                break
            out.write(x)
    try:
        have = read_image(a.sevenzip, sqfs, problems)
    finally:
        os.remove(sqfs)
    with open(a.list, 'rb') as f:
        list_bytes = f.read()
    with open(a.list_sig, 'rb') as f:
        sig_bytes = f.read()
    files = json.loads(list_bytes.decode('utf-8'))['files']
    listed = set()
    for e in files:
        rel = e['path']
        listed.add(rel)
        h = have.get(rel)
        if h is None:
            problems.append(f'listed, not in the image: {rel}')
            continue
        if h[0] != 'f' or len(h) < 3 or h[2] != e['sha256']:
            problems.append(f'{rel}: not the listed file in the image')
        elif bool(h[1] & 0o111) != bool(e['exec']):
            problems.append(f'{rel}: mode {oct(h[1])} in the image, exec {e["exec"]} in the list')
    for name, want in (('release.json', list_bytes), ('release.json.sig', sig_bytes)):
        h = have.get(name)
        listed.add(name)
        if h is None or h[0] != 'f' or len(h) < 3 or h[2] != hashlib.sha256(want).hexdigest():
            problems.append(f'{name} in the image is not the release\'s')
    for rel, h in sorted(have.items()):
        if rel not in listed and rel not in APPIMAGE_ONLY and h[0] != 'd':
            problems.append(f'in the image, not in the list: {rel}')
    if problems:
        for line in problems[:40]:
            print('  ' + line)
        sys.exit(f'check_appimage: {len(problems)} problem(s)')
    print(f'check_appimage: the AppImage holds the {len(files)} listed files, their modes and the signed list')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    for k in ('--appimage', '--sevenzip'):
        ap.add_argument(k, required=True)
    for k in ('--runtime', '--sqfs', '--manifest', '--list', '--list-sig', '--work'):
        ap.add_argument(k)
    a = ap.parse_args()
    if a.list:
        if not a.list_sig or not a.work:
            sys.exit('check_appimage: --list needs --list-sig and --work')
        return check_against_list(a)
    if not a.runtime or not a.sqfs or not a.manifest:
        sys.exit('check_appimage: --runtime, --sqfs and --manifest (or --list)')
    problems = []

    # 1. The runtime, then the squashfs.
    with open(a.runtime, 'rb') as f:
        runtime = f.read()
    offset = elf_end(runtime)
    if offset != len(runtime):
        problems.append(f'the runtime ELF ends at {offset}, its file is {len(runtime)} bytes')
    if runtime[8:11] != b'AI\x02':
        problems.append('the runtime has no AppImage type-2 mark')
    if os.path.getsize(a.appimage) != len(runtime) + os.path.getsize(a.sqfs):
        problems.append('the AppImage is not the runtime and the squashfs together')
    with open(a.appimage, 'rb') as img, open(a.sqfs, 'rb') as sq:
        if img.read(len(runtime)) != runtime:
            problems.append('the AppImage does not start with the runtime')
        while True:
            x, y = img.read(1 << 22), sq.read(1 << 22)
            if x != y:
                problems.append('the AppImage\'s squashfs part differs from the squashfs')
                break
            if not x:
                break
    with open(a.sqfs, 'rb') as sq:
        sb = sq.read(96)
    magic, inodes, _mtime, block_size, _frags, comp = struct.unpack_from('<IIIIIH', sb, 0)
    if magic != 0x73717368:
        problems.append('no squashfs superblock')
    if comp != 6:
        problems.append(f'squashfs compression {comp}, not zstd (6)')

    # 2. 7-Zip's listing and its unpack.
    with open(a.manifest, encoding='utf-8') as f:
        want = json.load(f)
    have = read_image(a.sevenzip, a.sqfs, problems)
    for rel, w in sorted(want.items()):
        h = have.get(rel)
        if h is None:
            problems.append(f'missing from the image: {rel}')
        elif h[0] != w[0] or h[1] != w[1] or (w[0] != 'd' and (len(h) < 3 or h[2] != w[2])):
            problems.append(f'{rel}: {h} in the image, {w} put in')
    for rel, h in sorted(have.items()):
        if rel not in want and (h[0] != 'd' or h[1] != 0o755):
            problems.append(f'in the image, not put in: {rel} {h}')

    if problems:
        for line in problems[:40]:
            print('  ' + line)
        sys.exit(f'check_appimage: {len(problems)} problem(s)')
    files = sum(1 for w in want.values() if w[0] == 'f')
    links = sum(1 for w in want.values() if w[0] == 'l')
    print(f'check_appimage: runtime {len(runtime)} bytes, then the squashfs (zstd, {block_size // 1024} KiB blocks, '
          f'{inodes} inodes); 7-Zip reads {files} files and {links} links as they went in, modes included')


if __name__ == '__main__':
    main()
