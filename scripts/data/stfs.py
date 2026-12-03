#!/usr/bin/env python3
"""Read Xbox 360 STFS packages (CON/LIVE/PIRS): print header info, list files, extract.

    python stfs.py info <pkg> [...]           header + file listing
    python stfs.py verify <pkg> [...]         check every file block's SHA-1 (writes nothing)
    python stfs.py extract <pkg> <out_dir> [pattern ...]
                                              extract every file (or only paths matching one of the
                                              fnmatch patterns, case-insensitive, e.g. '*.slt'
                                              'Media/DLCZips/*.zip'), verifying each block's SHA-1
    python stfs.py compare <pkg> <dir> [--ignore pattern ...]
                                              check a folder of loose files against the package:
                                              byte-identical, missing, extra (writes nothing)

Layout notes (Free60 STFS docs / Xenia stfs_container_device):
  * Blocks are 0x1000 bytes and start at round_up(header_size, 0x1000).
  * Every 170 data blocks are preceded by a level-0 hash table; every 170 L0 tables by an L1
    table, and so on. Each table is 1 block (read-only packages) or 2 blocks (two copies).
  * File-table fields are little-endian 24-bit; hash-entry "next block" is big-endian 24-bit.
"""
import argparse
import fnmatch
import hashlib
import io
import os
import struct
import sys
from pathlib import Path

BLOCK = 0x1000
PER_LEVEL = (170, 170 ** 2, 170 ** 3)
CONTENT_TYPES = {
    0x00000001: "Saved Game", 0x00000002: "Marketplace Content", 0x00000003: "Publisher",
    0x00001000: "Xbox 360 Title", 0x00002000: "IPTV Pause Buffer", 0x00004000: "Installed Game",
    0x00005000: "Xbox Original Game", 0x00007000: "Game on Demand", 0x00009000: "Avatar Item",
    0x00010000: "Profile", 0x00020000: "Gamer Picture", 0x00030000: "Theme",
    0x00040000: "Cache File", 0x00050000: "Storage Download", 0x00060000: "Xbox Saved Game",
    0x00070000: "Xbox Download", 0x00080000: "Game Demo", 0x00090000: "Video",
    0x000A0000: "Game Title", 0x000B0000: "Installer (Title Update)", 0x000C0000: "Game Trailer",
    0x000D0000: "Arcade Title", 0x000E0000: "XNA", 0x000F0000: "License Store",
    0x00100000: "Movie", 0x00200000: "TV", 0x00300000: "Music Video", 0x00400000: "Game Video",
    0x00500000: "Podcast Video", 0x00600000: "Viral Video", 0x02000000: "Community Game",
}


def u24le(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16)


def u24be(b, o):
    return (b[o] << 16) | (b[o + 1] << 8) | b[o + 2]


def xver(v):
    return f"{v >> 28}.{(v >> 24) & 0xF}.{(v >> 8) & 0xFFFF}.{v & 0xFF}"


def utf16(b):
    return b.decode("utf-16-be", "replace").split("\0")[0]


class Refused(ValueError):
    """A file table no reader may follow: a name that would leave the folder it is extracted to, or a folder
    inside itself."""


_DEVICES = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"}


def name_problem(name):
    """Why one file-table name can't be a file or folder name (None: it can). The rule of setup's
    NamePartProblem (setup/core/src/zip.cpp): '.', '..', a slash, backslash or colon, a control character, a
    dot or space at the end (Windows drops them), a Windows device name with any extension."""
    if not name:
        return "an empty name"
    if name in (".", ".."):
        return f"the name {name!r}"
    if any(c in "/\\:" or ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        return f"the name {name!r}"
    if name[-1] in ". ":
        return f"the name {name!r} ends in a dot or space"
    base = name.split(".", 1)[0].rstrip(" ").lower()
    if base in _DEVICES or (len(base) == 4 and base[:3] in ("com", "lpt") and base[3].isdigit()):
        return f"the Windows device name {name!r}"
    return None


def inside(root, rel):
    """root / rel, refused when it would not lie inside root (the last check before a write)."""
    root = Path(root)
    dst = root / rel
    r = Path(os.path.normpath(os.path.abspath(root)))
    d = Path(os.path.normpath(os.path.abspath(dst)))
    if d == r or r not in d.parents:
        raise Refused(f"{rel}: a path outside {root}")
    return dst


class Stfs:
    def __init__(self, path: Path):
        self.path = path
        self.f = path.open("rb")
        h = self.f.read(0xA000)
        self.magic = h[:4].decode("ascii", "replace")
        if self.magic not in ("CON ", "LIVE", "PIRS"):
            raise ValueError(f"{path}: not an STFS package (magic {h[:4]!r})")
        # License table: 16 x (licensee id, bits, flags). The licensee FFFFFFFFFFFFFFFF is everyone;
        # a title reads the bits of its content as the license mask.
        self.licenses = [lic for lic in (struct.unpack_from(">QII", h, 0x22C + i * 16) for i in range(16))
                         if any(lic)]
        (self.header_size, self.content_type, self.metadata_version) = struct.unpack_from(">III", h, 0x340)
        self.content_size = struct.unpack_from(">Q", h, 0x34C)[0]
        (self.media_id, self.version, self.base_version, self.title_id) = struct.unpack_from(">IIII", h, 0x354)
        self.platform, self.exe_type, self.disc_no, self.disc_count = h[0x364:0x368]
        vd = 0x379
        self.vd_flags = h[vd + 2]
        self.ft_block_count = struct.unpack_from("<H", h, vd + 3)[0]
        self.ft_block = u24le(h, vd + 5)
        self.top_hash = h[vd + 8:vd + 0x1C]
        self.total_blocks, self.free_blocks = struct.unpack_from(">II", h, vd + 0x1C)
        self.descriptor_type = struct.unpack_from(">I", h, 0x3A9)[0]
        self.display_name = utf16(h[0x411:0x411 + 0x80])
        self.description = utf16(h[0xD11:0xD11 + 0x80])
        self.publisher = utf16(h[0x1611:0x1611 + 0x80])
        self.title_name = utf16(h[0x1691:0x1691 + 0x80])
        self.data_start = (self.header_size + BLOCK - 1) & ~(BLOCK - 1)
        if self.descriptor_type != 0:
            raise ValueError(f"{path}: SVOD packages are not supported")
        # Table copies per hash level: flag bit 0 = read-only format (one copy). Verify by parsing.
        preferred = 1 if (self.vd_flags & 1) else 2
        refused = None
        for tables in (preferred, 3 - preferred):
            self.tables = tables
            try:
                self.entries = self._read_file_table()
                break
            except Refused as e:
                refused = e
            except (ValueError, EOFError):
                continue
        else:
            raise ValueError(f"{path}: {refused}" if refused else f"{path}: could not parse file table")

    # -- block addressing ------------------------------------------------------------------
    def backing_block(self, idx):
        block = idx
        for base in PER_LEVEL:
            block += ((idx + base) // base) * self.tables
            if idx < base:
                break
        return block

    def read_block(self, idx):
        self.f.seek(self.data_start + self.backing_block(idx) * BLOCK)
        return self.f.read(BLOCK)

    def _table_block(self, idx, level):
        """Backing block of the first copy of the level-`level` hash table covering data block idx."""
        if level == 0:
            return self.backing_block((idx // 170) * 170) - self.tables
        if level == 1:  # after data group 0 for the first table, else before its first L0 table
            first = (idx // PER_LEVEL[1]) * PER_LEVEL[1]
            if first == 0:
                return 170 + self.tables
            return self.backing_block(first) - 2 * self.tables
        return 170 * (170 + self.tables) + self.tables  # level 2: one table, after L1 group 0's span

    def hash_entry(self, idx, data=None):
        """L0 hash entry (sha1, status, next) for data block idx. With two table copies per level
        (writeable packages: saves), the active copy is chosen top-down: the volume flags' root
        active index for the top table, then bit 0x40 of each parent entry's status byte.
        `data` is unused (older callers pass the block)."""
        copy = 0
        if self.tables == 2:
            top = 0 if self.total_blocks <= PER_LEVEL[0] else 1 if self.total_blocks <= PER_LEVEL[1] else 2
            copy = (self.vd_flags >> 1) & 1
            for level in range(top, 0, -1):
                entry = (idx // PER_LEVEL[level - 1]) % 170
                self.f.seek(self.data_start + (self._table_block(idx, level) + copy) * BLOCK + entry * 0x18)
                e = self.f.read(0x18)
                if len(e) != 0x18:
                    raise EOFError(f"{self.path}: cut short (the hash table of block {idx} is past its end)")
                copy = (e[0x14] >> 6) & 1
        self.f.seek(self.data_start + (self._table_block(idx, 0) + copy) * BLOCK + (idx % 170) * 0x18)
        e = self.f.read(0x18)
        if len(e) != 0x18:
            raise EOFError(f"{self.path}: cut short (the hash table of block {idx} is past its end)")
        return e[:0x14], e[0x14], u24be(e, 0x15)

    # -- file table ------------------------------------------------------------------------
    def _read_file_table(self):
        entries = []
        idx = self.ft_block
        for _ in range(self.ft_block_count):
            if idx >= self.total_blocks:
                raise ValueError("file table block out of range")
            blk = self.read_block(idx)
            if len(blk) != BLOCK:
                raise ValueError("file table block past the end of the file")
            for off in range(0, BLOCK, 0x40):
                e = blk[off:off + 0x40]
                flags = e[0x28]
                name_len = flags & 0x3F
                if name_len == 0:
                    continue
                name = e[:name_len]
                if not all(0x20 <= c < 0x7F for c in name):
                    raise ValueError("bad file name")
                why = name_problem(name.decode("ascii"))
                if why:
                    raise Refused(f"a file name in it is not allowed: {why}")
                ent = {
                    "name": name.decode("ascii"),
                    "dir": bool(flags & 0x80),
                    "consecutive": bool(flags & 0x40),
                    "valid_blocks": u24le(e, 0x29),
                    "alloc_blocks": u24le(e, 0x2C),
                    "start": u24le(e, 0x2F),
                    "parent": struct.unpack_from(">H", e, 0x32)[0],
                    "size": struct.unpack_from(">I", e, 0x34)[0],
                }
                if not ent["dir"] and ent["size"] and ent["start"] >= self.total_blocks:
                    raise ValueError("file start out of range")
                entries.append(ent)
            if len(entries) == 0:
                raise ValueError("empty file table")
            _, _, nxt = self.hash_entry(idx)
            idx = idx + 1 if nxt == 0xFFFFFF else nxt  # 0 is a real block (saves use it)
        # every chain of parents must end at the root: one pass, each entry settled once
        state = [0] * len(entries)   # 0 not yet, 1 on the chain being walked, 2 ends
        for i in range(len(entries)):
            chain, at = [], i
            while at != 0xFFFF:
                if at >= len(entries):
                    raise Refused("a parent past the file table (a damaged file table)")
                if state[at] == 2:
                    break
                if state[at] == 1:
                    raise Refused("a folder in it is inside itself (a damaged file table)")
                state[at] = 1
                chain.append(at)
                at = entries[at]["parent"]
            for c in chain:
                state[c] = 2
        return entries

    def path_of(self, i):
        parts = []
        while i != 0xFFFF:
            if len(parts) > len(self.entries):
                raise Refused("a folder inside itself")
            e = self.entries[i]
            parts.append(e["name"])
            i = e["parent"]
        return "/".join(reversed(parts))

    def iter_file_blocks(self, ent):
        """Yield (block_index, data) for a file, following the hash chain unless consecutive."""
        n = (ent["size"] + BLOCK - 1) // BLOCK
        idx = ent["start"]
        for i in range(n):
            data = self.read_block(idx)
            yield idx, data
            if i + 1 == n:
                break
            if ent["consecutive"]:
                idx += 1
            else:
                idx = self.hash_entry(idx)[2]

    def open_entry(self, i):
        """A seekable read-only file object over file entry i (no SHA-1 checks): lets zipfile / FZip
        read a zip inside the package in place, e.g. one car's files out of a 700 MB pack zip."""
        return EntryReader(self, self.entries[i])

    def verify(self):
        """(files, blocks, bad blocks): every file block against its level-0 hash entry."""
        files = blocks = bad = 0
        for ent in self.entries:
            if ent["dir"]:
                continue
            files += 1
            for idx, data in self.iter_file_blocks(ent):
                blocks += 1
                sha, _, _ = self.hash_entry(idx)
                if hashlib.sha1(data).digest() != sha:
                    bad += 1
        return files, blocks, bad

    def extract(self, out_dir: Path, patterns=None):
        out_dir.mkdir(parents=True, exist_ok=True)
        bad = 0
        for i, ent in enumerate(self.entries):
            rel = self.path_of(i)
            dst = inside(out_dir, rel)
            if patterns and not any(fnmatch.fnmatch(rel.lower(), p.lower()) for p in patterns):
                continue
            if ent["dir"]:
                dst.mkdir(parents=True, exist_ok=True)
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            remaining = ent["size"]
            with dst.open("wb") as out:
                for idx, data in self.iter_file_blocks(ent):
                    sha, _, _ = self.hash_entry(idx)
                    if hashlib.sha1(data).digest() != sha:
                        bad += 1
                    out.write(data[:min(BLOCK, remaining)])
                    remaining -= BLOCK
            print(f"  {rel}  {ent['size']:,} bytes")
        return bad

    def compare(self, root: Path):
        """(same, differ, missing, extra) path lists: every package file against root/<path>
        (case-insensitive on Windows), and root's files the package lacks. Writes nothing."""
        same, differ, missing = [], [], []
        seen = set()
        for i, ent in enumerate(self.entries):
            if ent["dir"]:
                continue
            rel = self.path_of(i)
            loose = root / rel
            seen.add(rel.lower())
            if not loose.is_file():
                missing.append(rel)
                continue
            with loose.open("rb") as f:
                ok = loose.stat().st_size == ent["size"]
                remaining = ent["size"]
                for _, data in self.iter_file_blocks(ent) if ok else ():
                    n = min(BLOCK, remaining)
                    if f.read(n) != data[:n]:
                        ok = False
                        break
                    remaining -= n
            (same if ok else differ).append(rel)
        extra = sorted(p.relative_to(root).as_posix() for p in root.rglob("*")
                       if p.is_file() and p.relative_to(root).as_posix().lower() not in seen)
        return same, differ, missing, extra


class EntryReader(io.RawIOBase):
    """Stfs.open_entry: the file's data blocks in order (consecutive, or the hash chain)."""

    def __init__(self, s, ent):
        self.s, self.size, self.pos, self.cache = s, ent["size"], 0, {}
        self.name = ent["name"]
        n = (ent["size"] + BLOCK - 1) // BLOCK
        if ent["consecutive"]:
            self.blocks = list(range(ent["start"], ent["start"] + n))
        else:
            self.blocks, idx = [], ent["start"]
            for k in range(n):
                self.blocks.append(idx)
                if k + 1 < n:
                    idx = s.hash_entry(idx)[2]

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else self.pos + off if whence == 1 else self.size + off
        return self.pos

    def _block(self, k):
        if k not in self.cache:
            if len(self.cache) > 4096:
                self.cache.clear()
            self.cache[k] = self.s.read_block(self.blocks[k])
        return self.cache[k]

    def read(self, n=-1):
        n = self.size - self.pos if n is None or n < 0 else n
        n = max(0, min(n, self.size - self.pos))
        out = bytearray()
        while n:
            k, o = divmod(self.pos, BLOCK)
            b = self._block(k)[o:o + n]
            if not b:   # a block past the end of a cut-short package: nothing more will come
                raise EOFError(f"{self.s.path}: cut short ({self.name}: block {self.blocks[k]} is past its end)")
            out += b
            self.pos += len(b)
            n -= len(b)
        return bytes(out)

    def readinto(self, b):
        d = self.read(len(b))
        b[:len(d)] = d
        return len(d)


def print_info(p: Stfs):
    print(f"== {p.path}")
    print(f"  magic          {p.magic.strip()}   metadata v{p.metadata_version}   header 0x{p.header_size:X}")
    print(f"  content type   0x{p.content_type:08X} ({CONTENT_TYPES.get(p.content_type, '?')})")
    print(f"  title id       {p.title_id:08X}   media id {p.media_id:08X}")
    print(f"  version        {xver(p.version)}   base {xver(p.base_version)}   disc {p.disc_no}/{p.disc_count}")
    print(f"  display name   {p.display_name}")
    if p.description:
        print(f"  description    {p.description}")
    print(f"  title/publisher {p.title_name} / {p.publisher}")
    for licensee, bits, flags in p.licenses:
        print(f"  license        {licensee:016X}   bits {bits:08X}   flags {flags:08X}")
    print(f"  content size   {p.content_size:,}   blocks {p.total_blocks} used / {p.free_blocks} free   "
          f"hash tables x{p.tables} (flags 0x{p.vd_flags:02X})")
    for i, e in enumerate(p.entries):
        kind = "dir " if e["dir"] else "file"
        extra = "" if e["dir"] else f"{e['size']:>12,}  start {e['start']}{'' if e['consecutive'] else ' (chained)'}"
        print(f"    {kind} {p.path_of(i):48} {extra}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("info")
    a.add_argument("packages", nargs="+", type=Path)
    v = sub.add_parser("verify")
    v.add_argument("packages", nargs="+", type=Path)
    b = sub.add_parser("extract")
    b.add_argument("package", type=Path)
    b.add_argument("out_dir", type=Path)
    b.add_argument("patterns", nargs="*", help="fnmatch patterns on the package path (default: all)")
    c = sub.add_parser("compare")
    c.add_argument("package", type=Path)
    c.add_argument("dir", type=Path)
    c.add_argument("--ignore", nargs="*", default=[], help="fnmatch patterns of extra files to ignore")
    args = ap.parse_args()

    if args.cmd == "compare":
        p = Stfs(args.package)
        same, differ, missing, extra = p.compare(args.dir)
        extra = [e for e in extra if not any(fnmatch.fnmatch(e.lower(), g.lower()) for g in args.ignore)]
        for label, items in (("DIFFERENT", differ), ("MISSING", missing), ("EXTRA (not in package)", extra)):
            for rel in items:
                print(f"  {label:24} {rel}")
        print(f"{p.path.name}: {len(same)} identical, {len(differ)} different, {len(missing)} missing, "
              f"{len(extra)} extra")
        return 0 if not (differ or missing or extra) else 2

    if args.cmd == "info":
        for pkg in args.packages:
            print_info(Stfs(pkg))
        return 0
    if args.cmd == "verify":
        failed = 0
        for pkg in args.packages:
            p = Stfs(pkg)
            files, blocks, bad = p.verify()
            failed += bool(bad)
            print(f"{'BAD' if bad else 'ok '}  {pkg.name}  {p.display_name}: {files} files, {blocks} blocks"
                  + (f", {bad} FAILED SHA-1" if bad else ""))
        return 2 if failed else 0
    p = Stfs(args.package)
    print_info(p)
    print(f"extracting to {args.out_dir}")
    bad = p.extract(args.out_dir, args.patterns)
    if bad:
        print(f"WARNING: {bad} block(s) failed SHA-1 verification", file=sys.stderr)
        return 2
    print("all blocks verified against the package hash tables")
    return 0


if __name__ == "__main__":
    sys.exit(main())
