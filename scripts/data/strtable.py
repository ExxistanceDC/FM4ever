#!/usr/bin/env python3
"""Read and write Forza Motorsport 4 / Forza Horizon string tables (`.str`, magic "LSB2").

    python strtable.py dump <file.str> [pattern]          key, name, text (fnmatch on name or text)
    python strtable.py get <file.str> <key|_&id> [...]     look up entries by 16-bit key or string ID
    python strtable.py hash <name> [...]                   the 16-bit key of a name (and its _& ID
                                                           in Data_Car, table hash 0xCD49)
    python strtable.py check <file.str|zip> [...]          parse -> write must be byte-identical, and
                                                           every key must equal the hash of its name
    python strtable.py add <in.str> <out.str> <name>=<text> [...]
                                                           add (or replace) entries

A string ID in the game database is `_&<decimal>` = (table hash << 16) | key.  Big-endian layout
(completed here from our own files; the writer reproduces
every table of FM4's pack-39 string zip byte for byte):

  0x00 "LSB2", u32 1, u32 2 (meaning unknown, kept), u32 header size 0x24, u32 section count 4,
       four u32 section offsets (0 = absent).  Sections follow each other without gaps.
  section 0, text : u32 size, u32 N, N x (u16 key, u32 character offset) sorted by key, FF FF,
                    u32 total characters, the UTF-16BE NUL-terminated strings in key order, then
                    one more 00 00 that the character count leaves out.
  section 1, names: u32 size, u32 N, N x (u16 key, u16 1-based authoring index, u32 byte offset)
                    sorted by key, then the NUL-terminated ASCII names in authoring order.
  section 2, notes: u32 size, u32 M, M x (u8, u16 key, u8, u32 byte offset), then NUL-terminated
                    ASCII editor notes (a key can have several); kept as read.
  section 3, order: u32 size, u32 N, N x u16 key of the entry with authoring index i+1.
  Sizes include the u32 size field itself.

Key hash (checked here on every entry of the tables we read): over the
lower-cased name, h = 0xFFFF; for each character h ^= c, then h = rotate-left(h, 7) in 16 bits.
The same function gives the table hash of the table name (Data_Car -> 0xCD49).

Stdlib only; written from our own analysis of the files.
"""
import argparse
import fnmatch
import struct
import sys
from pathlib import Path


def key_hash(name):
    """16-bit key of a string name (or table hash of a table name)."""
    h = 0xFFFF
    for ch in name.lower():
        h ^= ord(ch)
        h = ((h << 7) | (h >> 9)) & 0xFFFF
    return h


class Entry:
    __slots__ = ("key", "index", "name", "text")

    def __init__(self, key, index, name="", text=""):
        self.key = key
        self.index = index
        self.name = name
        self.text = text


class StrTable:
    def __init__(self, data: bytes = None):
        self.entries = {}                  # key -> Entry
        self.notes = []                    # [u8, key, u8, text, blob rank] in table order
        self.version = (1, 2)
        self.has_names = self.has_notes = self.has_order = True
        if data is not None:
            self._parse(data)

    # -- reading -----------------------------------------------------------------------------
    def _parse(self, data):
        if data[:4] != b"LSB2":
            raise ValueError(f"not an LSB2 string table (magic {data[:4]!r})")
        self.version = struct.unpack_from(">II", data, 4)
        hdr_size, count = struct.unpack_from(">II", data, 0x0C)
        if hdr_size != 0x24 or count != 4:
            raise ValueError(f"unexpected header size {hdr_size:#x} / section count {count}")
        offs = struct.unpack_from(">4I", data, 0x14)
        self.has_names, self.has_notes, self.has_order = bool(offs[1]), bool(offs[2]), bool(offs[3])
        if not offs[0]:
            raise ValueError("no text section")
        # text
        o = offs[0]
        size, n = struct.unpack_from(">II", data, o)
        ents = [struct.unpack_from(">HI", data, o + 8 + i * 6) for i in range(n)]
        p = o + 8 + n * 6
        if data[p:p + 2] != b"\xff\xff":
            raise ValueError("text section: FF FF marker missing")
        total = struct.unpack_from(">I", data, p + 2)[0]
        blob = data[p + 6:p + 6 + total * 2].decode("utf-16-be")
        for key, coff in ents:
            end = blob.find("\0", coff)
            self.entries[key] = Entry(key, 0, text=blob[coff:end])
        # names
        if offs[1]:
            o = offs[1]
            size, n = struct.unpack_from(">II", data, o)
            base = o + 8 + n * 8
            for i in range(n):
                key, idx, boff = struct.unpack_from(">HHI", data, o + 8 + i * 8)
                end = data.find(b"\0", base + boff)
                e = self.entries.setdefault(key, Entry(key, 0))
                e.index = idx
                e.name = data[base + boff:end].decode("ascii")
        # notes: a key may carry several; kept as a list in table order with their blob order
        self.notes = []
        if offs[2]:
            o = offs[2]
            size, n = struct.unpack_from(">II", data, o)
            base = o + 8 + n * 8
            raw = []
            for i in range(n):
                b0, key, b1, boff = struct.unpack_from(">BHBI", data, o + 8 + i * 8)
                end = data.find(b"\0", base + boff)
                raw.append([b0, key, b1, data[base + boff:end].decode("latin-1"), boff])
            rank = {id(r): j for j, r in enumerate(sorted(raw, key=lambda r: r[4]))}
            self.notes = [[b0, key, b1, text, rank[id(r)]] for r in raw for (b0, key, b1, text, _) in [r]]
        # order (authoring index -> key); used when the names section is absent
        if offs[3] and not offs[1]:
            o = offs[3]
            size, n = struct.unpack_from(">II", data, o)
            for i, key in enumerate(struct.unpack_from(f">{n}H", data, o + 8)):
                self.entries[key].index = i + 1

    @property
    def text(self):
        return {k: e.text for k, e in self.entries.items()}

    @property
    def names(self):
        return {k: e.name for k, e in self.entries.items() if e.name}

    def items(self):
        for k in sorted(self.entries):
            e = self.entries[k]
            yield k, e.name, e.text

    # -- editing -----------------------------------------------------------------------------
    def add(self, name, text, key=None):
        """Add or replace an entry; returns its key.  Refuses a key held by a different name."""
        key = key_hash(name) if key is None else key
        old = self.entries.get(key)
        if old is not None and old.name and old.name.lower() != name.lower():
            raise ValueError(f"key 0x{key:04X} of {name} is already used by {old.name}")
        if old is not None:
            old.text = text
            return key
        index = max((e.index for e in self.entries.values()), default=0) + 1
        self.entries[key] = Entry(key, index, name, text)
        return key

    # -- writing -----------------------------------------------------------------------------
    def to_bytes(self):
        keys = sorted(self.entries)
        by_index = sorted(self.entries.values(), key=lambda e: e.index)
        out = bytearray(b"LSB2")
        out += struct.pack(">II", *self.version)
        out += struct.pack(">II", 0x24, 4)
        out += b"\0" * 16                                  # section offsets, filled below
        offs = [0, 0, 0, 0]

        # text
        offs[0] = len(out)
        table = bytearray()
        blob = bytearray()
        chars = 0
        for k in keys:
            t = self.entries[k].text
            table += struct.pack(">HI", k, chars)
            enc = (t + "\0").encode("utf-16-be")
            blob += enc
            chars += len(enc) // 2
        # the blob is followed by one more UTF-16 NUL that the character count leaves out
        sec = struct.pack(">I", len(keys)) + table + b"\xff\xff" + struct.pack(">I", chars) + blob + b"\0\0"
        out += struct.pack(">I", 4 + len(sec)) + sec

        # names
        if self.has_names:
            offs[1] = len(out)
            pos = {}
            blob = bytearray()
            for e in by_index:
                pos[e.key] = len(blob)
                blob += e.name.encode("ascii") + b"\0"
            table = b"".join(struct.pack(">HHI", k, self.entries[k].index, pos[k]) for k in keys)
            sec = struct.pack(">I", len(keys)) + table + blob
            out += struct.pack(">I", 4 + len(sec)) + sec

        # notes (editor comments; kept as read, new entries get none)
        if self.has_notes:
            offs[2] = len(out)
            pos = {}
            blob = bytearray()
            for j, note in sorted(enumerate(self.notes), key=lambda jn: jn[1][4]):
                pos[j] = len(blob)
                blob += note[3].encode("latin-1") + b"\0"
            table = b"".join(struct.pack(">BHBI", note[0], note[1], note[2], pos[j])
                             for j, note in enumerate(self.notes))
            sec = struct.pack(">I", len(self.notes)) + table + blob
            out += struct.pack(">I", 4 + len(sec)) + sec

        # order
        if self.has_order:
            offs[3] = len(out)
            sec = struct.pack(">I", len(by_index)) + b"".join(struct.pack(">H", e.key) for e in by_index)
            out += struct.pack(">I", 4 + len(sec)) + sec

        struct.pack_into(">4I", out, 0x14, *offs)
        return bytes(out)


def parse_key(s):
    if s.startswith("_&"):
        return int(s[2:]) & 0xFFFF
    return int(s, 0)


def iter_tables(paths):
    """(label, bytes) of .str files and of the .str entries of zips (Forza LZX zips via fzip)."""
    for p in paths:
        p = Path(p)
        if p.suffix.lower() == ".zip":
            sys.path.insert(0, str(Path(__file__).parent))
            from fzip import FZip
            z = FZip(p)
            for info in z.infos(["*.str"]):
                yield f"{p.name}:{info.filename}", z.read(info)
            z.close()
        elif p.is_dir():
            for f in sorted(p.rglob("*.str")):
                yield str(f), f.read_bytes()
        else:
            yield str(p), p.read_bytes()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("dump")
    a.add_argument("file", type=Path)
    a.add_argument("pattern", nargs="?")
    g = sub.add_parser("get")
    g.add_argument("file", type=Path)
    g.add_argument("keys", nargs="+")
    h = sub.add_parser("hash")
    h.add_argument("names", nargs="+")
    c = sub.add_parser("check")
    c.add_argument("paths", nargs="+")
    d = sub.add_parser("add")
    d.add_argument("src", type=Path)
    d.add_argument("dst", type=Path)
    d.add_argument("entries", nargs="+", help="NAME=text")
    args = ap.parse_args()

    if args.cmd == "hash":
        for n in args.names:
            k = key_hash(n)
            print(f"{n}: key 0x{k:04X}  (in Data_Car: _&{(0xCD49 << 16) | k})")
        return 0
    if args.cmd == "check":
        ok = bad = keys = keybad = 0
        for label, data in iter_tables(args.paths):
            t = StrTable(data)
            same = t.to_bytes() == data
            for k, e in t.entries.items():
                if e.name:
                    keys += 1
                    if key_hash(e.name) != k:
                        keybad += 1
            ok += same
            bad += not same
            if not same:
                print(f"DIFFERS {label}")
        print(f"{ok} of {ok + bad} tables write back byte-identical; {keys - keybad} of {keys} keys "
              f"equal the hash of their name")
        return 1 if bad else 0
    if args.cmd == "add":
        t = StrTable(args.src.read_bytes())
        for item in args.entries:
            name, _, text = item.partition("=")
            k = t.add(name, text)
            print(f"{name}: key 0x{k:04X}")
        args.dst.write_bytes(t.to_bytes())
        return 0

    t = StrTable(args.file.read_bytes())
    if args.cmd == "dump":
        for k, name, text in t.items():
            if args.pattern and not (fnmatch.fnmatch(name.lower(), args.pattern.lower())
                                     or fnmatch.fnmatch(text.lower(), args.pattern.lower())):
                continue
            print(f"{k:5} 0x{k:04X}  {name:32} {text}")
        return 0
    for s in args.keys:
        k = parse_key(s)
        print(f"{s}: key 0x{k:04X}  {t.names.get(k, '?')}  {t.text.get(k, '?')!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
