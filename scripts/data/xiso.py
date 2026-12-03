#!/usr/bin/env python3
"""Read Xbox / Xbox 360 XDVDFS ("XISO") disc images as a stream, without unpacking the image.

    python xiso.py info    <image>                     partition, volume descriptor, file totals
    python xiso.py list    <image> [--listing F] [--dirs] [pattern ...]
                                                       files (sector, size, path); --dirs adds dirs
    python xiso.py extract <image> <out_dir> [pattern ...] [--listing F] [--dry-run]
                           [--skip-existing] [--min-free-gb N]
                                                       copy out the files matching any pattern
    python xiso.py verify  <image>                     read the whole image: SHA-1 / CRC-32 / MD5,
                                                       and for a zip the entry's stored CRC-32

Library use: open_file(image, path, listing=None) gives a seekable, read-only file object over one
file of a plain image (no copy), e.g. zipfile.ZipFile(open_file(iso, 'Media/cars/x.zip')) reads a car
zip in place (the FM2 model reader walks every Forza Motorsport 2 model this way). A zipped image has no
random access: open_file refuses it.

<image> is a plain .iso / .xiso, or a .zip holding one (its largest .iso entry, or the entry named
with --member). A zip entry is read as a decompression stream: a forward seek reads and drops, a
backward seek re-opens the entry and reads from the start. So every command is a forward pass:

  * the directory pass reads the directory tables in ascending sector order and rewinds only when
    a table lies behind the stream position (the rewind count is printed);
  * extraction sorts the selected files by sector and reads them in one forward pass.

--listing F caches the directory tree as JSON: written by the first run, read by later runs (after
checking the image size), which then skip the directory pass.

Patterns are fnmatch patterns on the '/'-separated path, case-insensitive ('*' also matches '/').
A pattern that names a directory selects everything below it ('Media/Tracks/NewYork').

Format (XDVDFS; all fields little-endian):
  * The game partition starts at 0 (rebuilt XISO), 0x2080000 (XGD3), 0xFD90000 (XGD2) or
    0x18300000 (XGD1) of a full (Redump-style) image. Sectors are 2048 bytes, numbered from the
    partition start.
  * Partition sector 32 is the volume descriptor: "MICROSOFT*XBOX*MEDIA", u32 root directory
    sector, u32 root directory size, u64 FILETIME, ..., the magic again at 0x7EC.
  * A directory table is a binary search tree of entries: u16 left, u16 right (child offsets in
    dwords from the table start; 0 = none), u32 sector, u32 size, u8 attributes (0x10 =
    directory), u8 name length, name. Entries are dword aligned and do not cross a sector; unused
    space is 0xFF. A file's data is contiguous from its sector. Directory sizes are table sizes.

Stdlib only. No per-file checksums exist in XDVDFS: extraction checks extents and sizes; content is
checked by 'verify' (whole image against the zip CRC) or by the formats inside (STFS SHA-1 via
stfs.py verify, Forza zip CRC-32 via fzip.py test).
"""
import argparse
import binascii
import bisect
import fnmatch
import hashlib
import io
import json
import shutil
import struct
import sys
import time
import zipfile
from pathlib import Path, PurePosixPath

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
# (name, partition offset) in the order a forward stream reaches their volume descriptors.
PARTITIONS = (("plain XISO", 0), ("XGD3", 0x2080000), ("XGD2", 0xFD90000), ("XGD1", 0x18300000))
ATTR_DIR = 0x10
CHUNK = 8 << 20
LISTING_VERSION = 1


def log(msg):
    print(msg, file=sys.stderr, flush=True)


class Image:
    """Forward-reading byte source over a plain file or one zip entry."""

    def __init__(self, path, member=None, progress=True):
        self.path = Path(path)
        self.zip = None
        self.info = None
        self.progress = progress
        if zipfile.is_zipfile(self.path):
            self.zip = zipfile.ZipFile(self.path)
            entries = [i for i in self.zip.infolist() if not i.is_dir()]
            if member:
                self.info = self.zip.getinfo(member)
            else:
                isos = [i for i in entries if i.filename.lower().endswith((".iso", ".xiso"))]
                pool = isos or entries
                if not pool:
                    raise ValueError(f"{self.path}: empty zip")
                self.info = max(pool, key=lambda i: i.file_size)
            self.size = self.info.file_size
            self.name = f"{self.path.name}!{self.info.filename}"
        else:
            self.size = self.path.stat().st_size
            self.name = self.path.name
        self.f = None
        self.pos = 0
        self.rewinds = 0
        self.bytes_read = 0
        self._open()

    def _open(self):
        if self.f is not None:
            self.f.close()
        self.f = self.zip.open(self.info) if self.zip else self.path.open("rb")
        self.pos = 0

    def close(self):
        if self.f is not None:
            self.f.close()
            self.f = None
        if self.zip is not None:
            self.zip.close()

    def _skip_to(self, off):
        if not self.zip:
            self.f.seek(off)
            self.pos = off
            return
        if off < self.pos:
            self.rewinds += 1
            self._open()
        last = time.time()
        while self.pos < off:
            n = min(CHUNK * 2, off - self.pos)
            got = self.f.read(n)
            if not got:
                raise EOFError(f"{self.name}: image ends at {self.pos:#x}, wanted {off:#x}")
            self.pos += len(got)
            self.bytes_read += len(got)
            if self.progress and time.time() - last > 15:
                last = time.time()
                log(f"    ... at {self.pos / 2**30:.2f} / {self.size / 2**30:.2f} GiB")

    def read_at(self, off, n):
        if off != self.pos:
            self._skip_to(off)
        data = self.f.read(n)
        self.pos += len(data)
        self.bytes_read += len(data)
        if len(data) != n:
            raise EOFError(f"{self.name}: short read at {off:#x} ({len(data)} of {n})")
        return data

    def iter_range(self, off, n):
        """Yield the n bytes at off in chunks."""
        if off != self.pos:
            self._skip_to(off)
        while n > 0:
            data = self.f.read(min(CHUNK, n))
            if not data:
                raise EOFError(f"{self.name}: short read at {self.pos:#x}")
            self.pos += len(data)
            self.bytes_read += len(data)
            n -= len(data)
            yield data


def find_partition(img):
    for name, base in PARTITIONS:
        off = base + 32 * SECTOR
        if off + SECTOR > img.size:
            continue
        vd = img.read_at(off, SECTOR)
        if vd[:20] == MAGIC and vd[0x7EC:0x7EC + 20] == MAGIC:
            root_sector, root_size, filetime = struct.unpack_from("<IIQ", vd, 20)
            return {"kind": name, "offset": base, "root_sector": root_sector,
                    "root_size": root_size, "filetime": filetime}
    raise ValueError(f"{img.name}: no XDVDFS volume descriptor at any known partition offset")


def parse_table(data, table_sector, where):
    """Entries (name, sector, size, attr) of one directory table, by walking its tree."""
    out = []
    stack = [0]
    seen = set()
    while stack:
        off = stack.pop()
        if off in seen:
            continue
        seen.add(off)
        if off + 14 > len(data):
            raise ValueError(f"{where}: entry offset {off:#x} outside the table (sector {table_sector})")
        left, right, sector, size, attr, nlen = struct.unpack_from("<HHIIBB", data, off)
        if left == 0xFFFF and right == 0xFFFF:
            continue  # padding: an empty directory
        if nlen == 0 or off + 14 + nlen > len(data) or (off % SECTOR) + 14 + nlen > SECTOR:
            raise ValueError(f"{where}: bad entry at {off:#x} of the table at sector {table_sector}")
        name = data[off + 14:off + 14 + nlen].decode("latin-1")
        if "/" in name or "\\" in name or ":" in name or name in (".", ".."):
            raise ValueError(f"{where}: unsafe name {name!r}")
        out.append((name, sector, size, attr))
        for child in (left, right):
            if child:
                stack.append(child * 4)
    return out


def read_tree(img):
    """Directory pass. Returns (partition dict, list of [path, sector, size, attr])."""
    part = find_partition(img)
    base = part["offset"]
    pending = []  # sorted [(sector, size, path)]
    if part["root_size"]:
        pending.append((part["root_sector"], part["root_size"], ""))
    entries = []
    tables = 0
    read = {}  # table sector -> the folder it was read for: a folder pointing at its own or an ancestor's table
    while pending:
        cur = (img.pos - base + SECTOR - 1) // SECTOR
        i = bisect.bisect_left(pending, (cur, -1, ""))
        if i == len(pending):
            i = 0  # every remaining table is behind the stream: rewind once for them
        sector, size, dpath = pending.pop(i)
        if sector in read:
            prev = read[sector]
            if prev == "" or dpath == prev or dpath.startswith(prev + "/"):
                raise ValueError(f"{img.name}: folder '{dpath}' points at the table of '{prev or '/'}' (sector "
                                 f"{sector}), a folder holding itself: a damaged image")
            continue   # another folder's table, read once (as setup's reader does)
        read[sector] = dpath
        span = (size + SECTOR - 1) // SECTOR * SECTOR
        if base + sector * SECTOR + span > img.size:
            raise ValueError(f"directory '{dpath}' extends past the image end")
        data = img.read_at(base + sector * SECTOR, span)[:size]
        tables += 1
        for name, s, sz, attr in parse_table(data, sector, dpath or "/"):
            path = f"{dpath}/{name}" if dpath else name
            entries.append([path, s, sz, attr])
            if attr & ATTR_DIR:
                if sz:
                    bisect.insort(pending, (s, sz, path))
            elif sz and base + s * SECTOR + sz > img.size:
                raise ValueError(f"{path}: extent past the image end")
    entries.sort(key=lambda e: e[0].lower())
    part["tables"] = tables
    return part, entries


def load_tree(img, listing):
    """The directory tree from the listing cache if it matches the image, else a directory pass."""
    if listing and Path(listing).is_file():
        doc = json.loads(Path(listing).read_text(encoding="utf-8"))
        if doc.get("version") == LISTING_VERSION and doc.get("image_size") == img.size:
            log(f"  using listing {listing} ({len(doc['entries'])} entries)")
            return doc["partition"], doc["entries"]
        log(f"  listing {listing} does not match this image; re-reading the directories")
    t0 = time.time()
    log(f"  directory pass over {img.name} ({img.size / 2**30:.2f} GiB)")
    part, entries = read_tree(img)
    log(f"  {part['tables']} directory tables, {len(entries)} entries, {img.rewinds} rewinds, "
        f"{time.time() - t0:.0f} s")
    if listing:
        doc = {"version": LISTING_VERSION, "image": img.name, "image_size": img.size,
               "partition": part, "entries": entries}
        Path(listing).parent.mkdir(parents=True, exist_ok=True)
        Path(listing).write_text(json.dumps(doc, indent=0), encoding="utf-8")
        log(f"  wrote {listing}")
    return part, entries


class ExtentFile(io.RawIOBase):
    """Seekable read-only view of one contiguous file extent of a plain image (see open_file)."""

    def __init__(self, path, offset, size, name=""):
        self.f = Path(path).open("rb")
        self.base, self.size, self.pos, self.name = offset, size, 0, name

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else self.pos + off if whence == 1 else self.size + off
        return self.pos

    def read(self, n=-1):
        n = self.size - self.pos if n is None or n < 0 else min(n, max(0, self.size - self.pos))
        self.f.seek(self.base + self.pos)
        data = self.f.read(n)
        self.pos += len(data)
        return data

    def readinto(self, b):
        d = self.read(len(b))
        b[:len(d)] = d
        return len(d)

    def close(self):
        if not self.closed:
            self.f.close()
        super().close()


_TREES = {}


def image_tree(image, listing=None):
    """(partition, entries) of a plain image, cached per process (`listing` as for load_tree)."""
    key = (str(image), str(listing))
    if key not in _TREES:
        img = Image(image, progress=False)
        try:
            if img.zip:
                raise ValueError(f"{img.name}: a zipped image is a stream; extract the file instead")
            _TREES[key] = load_tree(img, listing)
        finally:
            img.close()
    return _TREES[key]


def open_file(image, path, listing=None):
    """ExtentFile over the file `path` (case-insensitive, '/'-separated) of a plain image. `listing`
    is a --listing cache to skip the directory pass."""
    part, entries = image_tree(image, listing)
    want = path.replace("\\", "/").strip("/").lower()
    for p, sector, size, attr in entries:
        if p.lower() == want and not attr & ATTR_DIR:
            return ExtentFile(image, part["offset"] + sector * SECTOR, size, p)
    raise FileNotFoundError(f"{path} not in {image}")


def matcher(patterns):
    pats = [p.replace("\\", "/").strip("/").lower() for p in patterns or []]

    def match(path):
        if not pats:
            return True
        low = path.lower()
        return any(fnmatch.fnmatchcase(low, p) or fnmatch.fnmatchcase(low, p + "/*") for p in pats)
    return match


def safe_dest(out_dir, path):
    rel = PurePosixPath(path)
    if rel.is_absolute() or any(p in ("..", "") or ":" in p or "\\" in p for p in rel.parts):
        raise ValueError(f"unsafe path {path!r}")
    return out_dir.joinpath(*rel.parts)


def existing_parent(p):
    p = Path(p).resolve()
    while not p.exists():
        p = p.parent
    return p


# -- commands ---------------------------------------------------------------------------------
def cmd_info(args):
    img = Image(args.image, args.member)
    try:
        part, entries = load_tree(img, args.listing)
        files = [e for e in entries if not e[3] & ATTR_DIR]
        print(f"image           {img.name}")
        print(f"image size      {img.size:,} bytes")
        print(f"partition       {part['kind']} at {part['offset']:#x}")
        print(f"root directory  sector {part['root_sector']}, {part['root_size']} bytes")
        print(f"files           {len(files):,} in {len(entries) - len(files):,} directories, "
              f"{sum(e[2] for e in files):,} bytes")
        top = {}
        for e in files:
            key = e[0].split("/")[0] if "/" not in e[0] else e[0].split("/")[0] + "/"
            top[key] = top.get(key, 0) + e[2]
        for k in sorted(top, key=str.lower):
            print(f"  {k:40} {top[k]:>16,}")
    finally:
        img.close()


def cmd_list(args):
    img = Image(args.image, args.member)
    try:
        part, entries = load_tree(img, args.listing)
    finally:
        img.close()
    match = matcher(args.patterns)
    n = total = 0
    for path, sector, size, attr in entries:
        is_dir = bool(attr & ATTR_DIR)
        if (is_dir and not args.dirs) or not match(path):
            continue
        n += 1
        total += 0 if is_dir else size
        print(f"{sector:>8} {'<dir>' if is_dir else f'{size:,}':>14}  {path}")
    log(f"  {n} entries, {total:,} bytes")


def cmd_extract(args):
    img = Image(args.image, args.member)
    try:
        part, entries = load_tree(img, args.listing)
        base = part["offset"]
        match = matcher(args.patterns)
        out_dir = Path(args.out_dir)
        sel = [e for e in entries if not e[3] & ATTR_DIR and match(e[0])]
        dirs = [e for e in entries if e[3] & ATTR_DIR and match(e[0])]
        if args.skip_existing:
            def done(e):
                d = safe_dest(out_dir, e[0])
                return d.is_file() and d.stat().st_size == e[2]
            skipped = [e for e in sel if done(e)]
            sel = [e for e in sel if not done(e)]
            if skipped:
                log(f"  {len(skipped)} files already present with the right size, skipped")
        need = sum(e[2] for e in sel)
        log(f"  {len(sel)} files, {need:,} bytes ({need / 2**30:.2f} GiB) selected")
        if args.dry_run:
            for e in sel:
                print(f"{e[1]:>8} {e[2]:>14,}  {e[0]}")
            return 0
        free = shutil.disk_usage(existing_parent(out_dir)).free
        if free - need < args.min_free_gb * 2**30:
            log(f"  refusing: {free / 2**30:.2f} GiB free, {need / 2**30:.2f} GiB needed, "
                f"keep {args.min_free_gb} GiB free")
            return 2
        for e in dirs:
            safe_dest(out_dir, e[0]).mkdir(parents=True, exist_ok=True)
        sel.sort(key=lambda e: (e[1], e[0]))
        t0 = time.time()
        written = 0
        for path, sector, size, attr in sel:
            dst = safe_dest(out_dir, path)
            dst.parent.mkdir(parents=True, exist_ok=True)
            got = 0
            with dst.open("wb") as out:
                for chunk in img.iter_range(base + sector * SECTOR, size):
                    out.write(chunk)
                    got += len(chunk)
            if got != size or dst.stat().st_size != size:
                raise IOError(f"{path}: wrote {got} of {size} bytes")
            written += size
            if args.verbose:
                print(f"  {path}  {size:,}")
        dt = time.time() - t0
        log(f"  extracted {len(sel)} files, {written:,} bytes to {out_dir} in {dt:.0f} s "
            f"({img.rewinds} rewinds, {img.bytes_read / 2**30:.2f} GiB read)")
        return 0
    finally:
        img.close()


def cmd_verify(args):
    img = Image(args.image, args.member)
    try:
        sha1, md5, crc = hashlib.sha1(), hashlib.md5(), 0
        t0 = time.time()
        last = t0
        n = 0
        # Read to the end of the entry so zipfile also checks the stored CRC-32.
        while True:
            data = img.f.read(CHUNK)
            if not data:
                break
            sha1.update(data)
            md5.update(data)
            crc = binascii.crc32(data, crc)
            n += len(data)
            if time.time() - last > 30:
                last = time.time()
                log(f"    ... {n / 2**30:.2f} / {img.size / 2**30:.2f} GiB")
        ok = n == img.size
        if img.zip:
            ok = ok and crc == img.info.CRC
        print(f"image   {img.name}")
        print(f"size    {n:,} bytes (expected {img.size:,})")
        print(f"crc32   {crc:08x}" + (f" (zip entry {img.info.CRC:08x})" if img.zip else ""))
        print(f"md5     {md5.hexdigest()}")
        print(f"sha1    {sha1.hexdigest()}")
        print(f"result  {'OK' if ok else 'MISMATCH'}   {time.time() - t0:.0f} s")
        return 0 if ok else 1
    finally:
        img.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("image", help=".iso / .xiso, or a .zip holding one")
        p.add_argument("--member", help="zip entry to read (default: the largest .iso)")
        p.add_argument("--listing", help="JSON cache of the directory tree (read if valid, else written)")

    p = sub.add_parser("info")
    common(p)
    p = sub.add_parser("list")
    common(p)
    p.add_argument("patterns", nargs="*")
    p.add_argument("--dirs", action="store_true", help="also print directories")
    p = sub.add_parser("extract")
    common(p)
    p.add_argument("out_dir")
    p.add_argument("patterns", nargs="*", help="fnmatch patterns or directory paths (default: all)")
    p.add_argument("--dry-run", action="store_true", help="print the selection, write nothing")
    p.add_argument("--skip-existing", action="store_true", help="skip files already there with the right size")
    p.add_argument("--min-free-gb", type=float, default=1.0,
                   help="refuse if the output drive would drop below this (default 1)")
    p.add_argument("-v", "--verbose", action="store_true", help="print every file")
    p = sub.add_parser("verify")
    p.add_argument("image")
    p.add_argument("--member")
    args = ap.parse_args()
    if args.cmd == "verify":
        return cmd_verify(args)
    return {"info": cmd_info, "list": cmd_list, "extract": cmd_extract}[args.cmd](args) or 0


if __name__ == "__main__":
    sys.exit(main())
