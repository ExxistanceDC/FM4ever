#!/usr/bin/env python3
"""Read Forza Motorsport 4 .zip archives (compression method 21 = LZX, XMemCompress framing).

    python fzip.py list <zip> [pattern ...]               list entries (method, sizes, CRC)
    python fzip.py test <zip> [pattern ...]               decompress and check every CRC-32
    python fzip.py extract <zip> <out_dir> [pattern ...]  extract (CRC checked)
    python fzip.py cat <zip> <entry>                      write one entry to stdout
    python fzip.py create <zip> <src_dir>                 write a zip in the shipping layout with
                                                          stored (method 0) entries: version 10, no
                                                          local extra, central extra 0x1123 = data
                                                          offset, names relative to src_dir with '/'
    python fzip.py recompress [--stored | --lzx] [--include-lzx] [--check-py] <zip> [zip ...]
                                                          rewrite our zips with Deflate entries
                                                          (--stored: back to stored; --lzx: FM4's
                                                          LZX): the same entries, compared byte
                                                          for byte before the file is replaced;
                                                          zips with LZX entries (FM4's own)
                                                          skipped unless --include-lzx (ours only)
    python fzip.py lzxtest [--py-encoder-mb N] <zip ...>  the LZX encoder on every entry: both decoders
                                                          read it back (and the Python encoder gives the
                                                          C's bytes up to N MB); ratios and speeds
    python fzip.py lzxselftest [count]                    the same on made-up inputs (ctest)

Patterns are case-insensitive fnmatch globs matched against the whole entry path
(`*/carattribs.xml`, `media/cars/VIP_Viper_13/*`).  Stdlib only.  LZX is decoded by the C library
fm4native (setup\\native\\fm4lzx.c, loaded with ctypes) when it sits beside this file or FM4_NATIVE_LIB
(or FM4_LZX_LIB) names it (FM4ever Setup's converter folder has it); otherwise in pure Python, about 7 MB
of output per second on car archives (155 MB in 21 s), slower on poorly compressible data.  Both give the
same bytes; FM4_FZIP_PURE=1 forces the Python decoder (FM4_NATIVE_PURE=1 every Python path).
The LZX encoder (write_zip(..., method=21)) is the same library's fm4lzxenc.c, about 100 MB of input per
second, or in pure Python (lzx_compress_py, the same bytes) at under 1 MB/s.  write_zip compresses its entries on
FM4_JOBS threads (default: every logical core; FM4ever Setup passes 1 to converters it runs side by side), each
entry alone and written in order, so the zip's bytes are the same for any number.

Format notes (verified against the CRC-32 of every entry of a car pack's archives, a disc car
zip, UI.zip, Livery.zip, a string table zip and the title update's media.zip; about 2,600
entries.  None sets the E8 flag, so the E8-translation path below is written from the LZX
description only.  Uncompressed blocks were checked on Driver.zip's GR2 files):
  * The archives are ordinary PKZIP files (no zip64, no data descriptors, no encryption) whose
    entries use method 0 (stored) or method 21.  Every central-directory record carries one extra
    field, ID 0x1123 with a 4-byte little-endian value = the absolute file offset of the entry's
    data (so the game can read an entry without parsing the local header).
  * A method-21 entry is a headerless XMemCompress "native LZX" stream: a sequence of chunks, one
    per LZX frame.  A chunk is `FF <u16 BE uncompressed size> <u16 BE compressed size>` followed by
    the payload when the frame is shorter than 0x8000 bytes, otherwise `<u16 BE compressed size>`
    and the payload (frame = 0x8000 bytes).  FM4's packer writes the last frame as an FF chunk even
    when it is a full 0x8000 (all 22,644 such entries in 400 disc zips).  There is no 0x0FF512EE
    stream header; the sizes come from the zip directory.  Every entry ends with five zero bytes after
    its last chunk.
  * The payload is standard LZX (the CAB variant: verbatim / aligned-offset / uncompressed blocks,
    three repeated offsets, pre-tree delta-coded code lengths).  The window is 128 KB (2^17, 34
    position slots, main tree of 528 symbols); the state is never reset inside an entry; the bit
    buffer restarts at every chunk.  The first frame starts with the 1-bit Intel E8 flag.
  * An uncompressed block (type 3) differs from the CAB rules in one way: its data carry no pad
    byte after an odd length, so the next block's bit stream starts at an odd byte and its 16-bit
    words keep that parity; the 1..16 pad bits before R0 R1 R2 align to those words.  A block can
    run on through the next frames and end mid-chunk.
  * LZX itself is described in Microsoft's "LZX DELTA Compression and Decompression" ([MS-PATCH])
    and the CAB SDK's LZXFMT.DOC; this decoder was written from the format description and
    checked against libmspack's behaviour (sdk\\rexglue-sdk\\thirdparty\\libmspack), not copied.
"""
import argparse
import fnmatch
import os
import struct
import sys
import zipfile
import zlib
from pathlib import Path

if os.environ.get("FM4_READS"):
    import fm4reads                # noqa: F401  (FM4ever Setup: which FM4 files a conversion reads)

METHOD_LZX = 21
FRAME = 0x8000
WINDOW_BITS = 17
POSITION_SLOTS = {15: 30, 16: 32, 17: 34, 18: 36, 19: 38, 20: 42, 21: 50}
PRETREE_SYMS = 20
ALIGNED_SYMS = 8
LENGTH_SYMS = 249

# Position slot -> number of extra bits and base offset (LZX "position footer" tables).
EXTRA_BITS = []
POSITION_BASE = []
_j = 0
for _i in range(0, 52, 2):
    EXTRA_BITS += [_j, _j]
    if _i != 0 and _j < 17:
        _j += 1
_b = 0
for _i in range(52):
    POSITION_BASE.append(_b)
    _b += 1 << EXTRA_BITS[_i]
del _i, _j, _b


class LzxError(Exception):
    pass


def _build(lens, what):
    """Canonical Huffman decode table: index = the next `maxlen` bits (MSB first) -> symbol."""
    maxlen = max(lens)
    if maxlen == 0:
        return None, 0
    buckets = [[] for _ in range(maxlen + 1)]
    for sym, n in enumerate(lens):
        if n:
            buckets[n].append(sym)
    table = [0] * (1 << maxlen)
    pos = 0
    for n in range(1, maxlen + 1):
        span = 1 << (maxlen - n)
        for sym in buckets[n]:
            table[pos:pos + span] = [sym] * span
            pos += span
    if pos != 1 << maxlen:
        raise LzxError(f"{what} tree is not a complete prefix code")
    return table, maxlen


class _Bits:
    """MSB-first bit reader over little-endian 16-bit words (block headers and tree lengths)."""

    def __init__(self, data, pos, buf, cnt):
        self.data = data
        self.pos = pos          # next byte to load
        self.buf = buf          # unread bits are the low `cnt` bits
        self.cnt = cnt

    def read(self, n):
        while self.cnt < n:
            p = self.pos
            d = self.data
            w = (d[p] if p < len(d) else 0) | ((d[p + 1] if p + 1 < len(d) else 0) << 8)
            self.buf = ((self.buf & ((1 << self.cnt) - 1)) << 16) | w
            self.cnt += 16
            self.pos = p + 2
        self.cnt -= n
        return (self.buf >> self.cnt) & ((1 << n) - 1)

    def sym(self, table, maxlen, lens):
        while self.cnt < maxlen:
            p = self.pos
            d = self.data
            w = (d[p] if p < len(d) else 0) | ((d[p + 1] if p + 1 < len(d) else 0) << 8)
            self.buf = ((self.buf & ((1 << self.cnt) - 1)) << 16) | w
            self.cnt += 16
            self.pos = p + 2
        s = table[(self.buf >> (self.cnt - maxlen)) & ((1 << maxlen) - 1)]
        self.cnt -= lens[s]
        return s

    def consumed_bits(self):
        return self.pos * 8 - self.cnt


def _read_lens(br, lens, first, last):
    """Read code lengths lens[first:last], delta-coded against their previous values."""
    pre = [br.read(4) for _ in range(PRETREE_SYMS)]
    table, maxlen = _build(pre, "pre")
    if table is None:
        raise LzxError("empty pre-tree")
    x = first
    while x < last:
        z = br.sym(table, maxlen, pre)
        if z == 17:
            n = br.read(4) + 4
            lens[x:x + n] = [0] * n
            x += n
        elif z == 18:
            n = br.read(5) + 20
            lens[x:x + n] = [0] * n
            x += n
        elif z == 19:
            n = br.read(1) + 4
            z = br.sym(table, maxlen, pre)
            v = (lens[x] - z) % 17
            lens[x:x + n] = [v] * n
            x += n
        else:
            lens[x] = (lens[x] - z) % 17
            x += 1
    if x != last:
        raise LzxError("code-length run overflows the tree")


def lzx_decompress(src, out_size, window_bits=WINDOW_BITS, stats=None):
    """Decompress one XMemCompress LZX stream (`src`, chunked) to `out_size` bytes: with the C decoder
    when it is there (native_library()), else in Python (lzx_decompress_py); the same bytes either way."""
    lib = native_library()
    if lib is None or out_size <= 0 or window_bits not in POSITION_SLOTS:
        return lzx_decompress_py(src, out_size, window_bits, stats)
    import ctypes
    if not isinstance(src, bytes):
        src = bytes(src)
    out = ctypes.create_string_buffer(out_size)
    err = ctypes.create_string_buffer(256)
    counts = (ctypes.c_int32 * 4)() if stats is not None else None
    if lib.fm4lzx_decompress(src, len(src), out, out_size, window_bits, counts, err, len(err)) != 0:
        raise LzxError(err.value.decode("ascii", "replace"))
    if counts is not None:
        for block_type in (1, 2, 3):
            if counts[block_type]:
                stats[block_type] = stats.get(block_type, 0) + counts[block_type]
        if counts[0]:
            stats["intel"] = stats.get("intel", 0) + 1
    return out.raw


# The C library (setup\native\: the LZX decoder fm4lzx.c, and model3car.py's fm4arcade.c):
# the library beside this file (FM4ever Setup's converter folder; stage_converter.py puts it there), or the one
# FM4_NATIVE_LIB (FM4_LZX_LIB) names. FM4_FZIP_PURE=1 forces the Python decoder, FM4_NATIVE_PURE=1 every
# Python path. Without the library everything runs in Python, as before.
NATIVE_NAME = {"win32": "fm4native.dll", "darwin": "fm4native.dylib"}.get(sys.platform, "fm4native.so")
NATIVE_VERSION = 1
_native = None
_loaded = None


def load_native():
    """The C library itself (loaded once), or None: not there, or FM4_NATIVE_PURE set. Its parts check their
    own interface versions (native_library here, model3car.native)."""
    global _loaded
    if _loaded is None:
        _loaded = False
        if not os.environ.get("FM4_NATIVE_PURE"):
            path = (os.environ.get("FM4_NATIVE_LIB") or os.environ.get("FM4_LZX_LIB")
                    or str(Path(__file__).resolve().parent / NATIVE_NAME))
            if os.path.isfile(path):
                import ctypes
                try:
                    _loaded = ctypes.CDLL(path)
                except OSError:
                    pass
    return _loaded or None


def native_library():
    """The loaded C decoder, or None (not there, FM4_FZIP_PURE set, or another interface version)."""
    global _native
    if _native is None:
        _native = False
        lib = None if os.environ.get("FM4_FZIP_PURE") else load_native()
        if lib is not None:
            import ctypes
            try:
                lib.fm4lzx_version.restype = ctypes.c_int
                lib.fm4lzx_version.argtypes = []
                if lib.fm4lzx_version() == NATIVE_VERSION:
                    lib.fm4lzx_decompress.restype = ctypes.c_int
                    lib.fm4lzx_decompress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                                      ctypes.c_size_t, ctypes.c_int, ctypes.c_void_p,
                                                      ctypes.c_char_p, ctypes.c_size_t]
                    _native = lib
            except AttributeError:
                pass
    return _native or None


def lzx_decompress_py(src, out_size, window_bits=WINDOW_BITS, stats=None):
    """Decompress one XMemCompress LZX stream (`src`, chunked) to `out_size` bytes, in Python: the
    reference the C decoder is checked against."""
    main_syms = 256 + (POSITION_SLOTS[window_bits] << 3)
    window = 1 << window_bits
    main_lens = [0] * main_syms
    len_lens = [0] * LENGTH_SYMS
    aligned_lens = [0] * ALIGNED_SYMS
    main_table = len_table = aligned_table = None
    main_max = len_max = aligned_max = 0
    out = bytearray(out_size)
    opos = 0
    r0 = r1 = r2 = 1
    block_type = 0
    block_length = 0
    block_remaining = 0
    header_read = False
    intel_size = 0
    intel_started = False
    intel_frames = []
    extra_bits = EXTRA_BITS
    position_base = POSITION_BASE
    sp = 0
    n_src = len(src)
    frame_no = 0

    while opos < out_size:
        if sp + 2 > n_src:
            raise LzxError(f"compressed data ends at output offset {opos:#x} of {out_size:#x}")
        if src[sp] == 0xFF:
            if sp + 5 > n_src:
                raise LzxError("truncated chunk header")
            frame_size = (src[sp + 1] << 8) | src[sp + 2]
            csize = (src[sp + 3] << 8) | src[sp + 4]
            sp += 5
        else:
            frame_size = FRAME
            csize = (src[sp] << 8) | src[sp + 1]
            sp += 2
        if csize == 0 or frame_size == 0 or sp + csize > n_src:
            raise LzxError(f"bad chunk header at {sp:#x} (frame {frame_size:#x}, size {csize:#x})")
        if frame_size > out_size - opos:
            raise LzxError("frame larger than the remaining output")
        chunk = src[sp:sp + csize]
        sp += csize
        frame_start = opos
        frame_end = opos + frame_size
        bp = 0                                   # byte position in the chunk
        bitbuf = 0                               # the bit buffer restarts with every chunk
        bitcnt = 0

        while opos < frame_end:
            if block_remaining == 0:
                # ---- block header (bit-level) ----
                br = _Bits(chunk, bp, bitbuf, bitcnt)
                if not header_read:
                    header_read = True
                    if br.read(1):
                        intel_size = (br.read(16) << 16) | br.read(16)
                block_type = br.read(3)
                block_length = (br.read(16) << 8) | br.read(8)
                block_remaining = block_length
                if stats is not None:
                    stats[block_type] = stats.get(block_type, 0) + 1
                if block_type == 1 or block_type == 2:
                    if block_type == 2:
                        aligned_lens = [br.read(3) for _ in range(ALIGNED_SYMS)]
                        aligned_table, aligned_max = _build(aligned_lens, "aligned")
                    _read_lens(br, main_lens, 0, 256)
                    _read_lens(br, main_lens, 256, main_syms)
                    main_table, main_max = _build(main_lens, "main")
                    if main_table is None:
                        raise LzxError("empty main tree")
                    if main_lens[0xE8]:
                        intel_started = True
                    _read_lens(br, len_lens, 0, LENGTH_SYMS)
                    len_table, len_max = _build(len_lens, "length")
                    # hand the unread bits over to the fast loop below
                    bitbuf = br.buf
                    bitcnt = br.cnt
                    bp = br.pos
                elif block_type == 3:
                    intel_started = True
                    # 1..16 bits of padding up to the next boundary of the bit stream's own 16-bit words,
                    # then R0 R1 R2.  The words start at the chunk's first byte, or after an odd-length
                    # uncompressed block at an odd byte: br.pos has their parity.
                    grid = br.pos & 1
                    used = br.consumed_bits() - 8 * grid
                    bp = grid + ((used + 16 - (used & 15)) >> 3)
                    if bp + 12 > len(chunk):
                        raise LzxError("truncated uncompressed block header")
                    r0, r1, r2 = struct.unpack_from("<3I", chunk, bp)
                    bp += 12
                    bitbuf = 0
                    bitcnt = 0
                else:
                    raise LzxError(f"bad block type {block_type} at output offset {opos:#x}")
                if block_length == 0:
                    raise LzxError("zero-length block")

            this_run = min(block_remaining, frame_end - opos)
            run_end = opos + this_run

            if block_type == 3:
                if bp + this_run > len(chunk):
                    raise LzxError("uncompressed block runs past the chunk")
                out[opos:run_end] = chunk[bp:bp + this_run]
                bp += this_run
                opos = run_end
                block_remaining -= this_run       # no pad byte after an odd length
                continue

            # ---- verbatim / aligned-offset block: the hot loop ----
            nwords = (len(chunk) - bp) >> 1
            words = struct.unpack_from(f"<{nwords}H", chunk, bp) + (0,) * 40
            wp = 0
            main_mask = (1 << main_max) - 1
            len_mask = (1 << len_max) - 1
            aligned_mask = (1 << aligned_max) - 1
            is_aligned = block_type == 2
            while opos < run_end:
                if bitcnt < 16:
                    bitbuf = ((bitbuf & 0xFFFF) << 16) | words[wp]
                    wp += 1
                    bitcnt += 16
                sym = main_table[(bitbuf >> (bitcnt - main_max)) & main_mask]
                bitcnt -= main_lens[sym]
                if sym < 256:
                    out[opos] = sym
                    opos += 1
                    continue
                sym -= 256
                length = sym & 7
                slot = sym >> 3
                if length == 7:
                    if len_table is None:
                        raise LzxError("length symbol with an empty length tree")
                    if bitcnt < 16:
                        bitbuf = ((bitbuf & 0xFFFF) << 16) | words[wp]
                        wp += 1
                        bitcnt += 16
                    s = len_table[(bitbuf >> (bitcnt - len_max)) & len_mask]
                    bitcnt -= len_lens[s]
                    length += s
                length += 2
                if slot > 2:
                    eb = extra_bits[slot]
                    off = position_base[slot] - 2
                    if not is_aligned or eb < 3:
                        if eb:
                            while bitcnt < eb:
                                bitbuf = ((bitbuf & 0xFFFF) << 16) | words[wp]
                                wp += 1
                                bitcnt += 16
                            bitcnt -= eb
                            off += (bitbuf >> bitcnt) & ((1 << eb) - 1)
                    else:
                        eb -= 3
                        if eb:
                            while bitcnt < eb:
                                bitbuf = ((bitbuf & 0xFFFF) << 16) | words[wp]
                                wp += 1
                                bitcnt += 16
                            bitcnt -= eb
                            off += ((bitbuf >> bitcnt) & ((1 << eb) - 1)) << 3
                        if aligned_table is None:
                            raise LzxError("aligned symbol with an empty aligned tree")
                        if bitcnt < 16:
                            bitbuf = ((bitbuf & 0xFFFF) << 16) | words[wp]
                            wp += 1
                            bitcnt += 16
                        s = aligned_table[(bitbuf >> (bitcnt - aligned_max)) & aligned_mask]
                        bitcnt -= aligned_lens[s]
                        off += s
                    r2 = r1
                    r1 = r0
                    r0 = off
                elif slot == 0:
                    off = r0
                elif slot == 1:
                    off = r1
                    r1 = r0
                    r0 = off
                else:
                    off = r2
                    r2 = r0
                    r0 = off
                start = opos - off
                if start < 0 or off > window:
                    raise LzxError(f"match offset {off:#x} out of range at output offset {opos:#x}")
                end = opos + length
                if end > frame_end:
                    raise LzxError(f"match crosses the frame end at output offset {opos:#x}")
                if off >= length:
                    out[opos:end] = out[start:start + length]
                elif off == 1:
                    out[opos:end] = out[start:opos] * length
                else:
                    out[opos:end] = (out[start:opos] * (length // off + 1))[:length]
                opos = end
            if wp > nwords + 2:
                raise LzxError(f"compressed chunk exhausted at output offset {opos:#x}")
            bp += wp * 2
            over = opos - run_end
            if over > block_remaining - this_run:
                raise LzxError("match crosses the block end")
            block_remaining -= this_run + over

        if intel_size and intel_started and frame_no < 32768 and frame_size > 10:
            intel_frames.append((frame_start, frame_size))
        frame_no += 1

    # Intel E8 call translation (never seen enabled in FM4 archives; implemented from the spec
    # and untested).  Done last because matches refer to the untranslated window.
    for frame_start, frame_size in intel_frames:
        p = frame_start
        stop = frame_start + frame_size - 10
        while p < stop:
            p = out.find(0xE8, p, stop)
            if p < 0:
                break
            cur = p
            absolute = struct.unpack_from("<i", out, p + 1)[0]
            if -cur <= absolute < intel_size:
                rel = absolute - cur if absolute >= 0 else absolute + intel_size
                struct.pack_into("<i", out, p + 1, rel)
            p += 5
    if stats is not None and intel_size:
        stats["intel"] = stats.get("intel", 0) + 1
    return bytes(out)


# -- the LZX encoder ------------------------------------------------------------------------------------
# FM4's method 21 as its own archives have it: one chunk per 32 KB
# frame, `<u16 BE chunk size>` + payload, the LAST frame (a full one too) as `FF <u16 BE frame size> <u16 BE chunk
# size>` + payload, then five zero bytes; 128 KB window; no E8 translation; one verbatim block per frame.  The C
# encoder (setup\native\fm4lzxenc.c, in fm4native) and lzx_compress_py give the same bytes: every rule of one is
# mirrored in the other.
LZX_CHAIN = 32          # hash-chain steps per search
LZX_NICE = 96           # a match this long ends the search (and the lazy look-ahead)
LZX_MIN_SIZE = 256      # entries this small stay stored, as in FM4's own archives
NATIVE_ENC_VERSION = 1
_native_enc = None

_ENC_WSIZE = 1 << WINDOW_BITS
_ENC_WMASK = _ENC_WSIZE - 1
_ENC_MAX_OFF = _ENC_WSIZE - 3
_ENC_MAX_MATCH = 257
_ENC_TOO_FAR = 8192
_ENC_MAIN_SYMS = 256 + (POSITION_SLOTS[WINDOW_BITS] << 3)


def native_encoder():
    """The loaded C encoder, or None (not there, FM4_FZIP_PURE set, or another interface version)."""
    global _native_enc
    if _native_enc is None:
        _native_enc = False
        lib = None if os.environ.get("FM4_FZIP_PURE") else load_native()
        if lib is not None:
            import ctypes
            try:
                lib.fm4lzxenc_version.restype = ctypes.c_int
                lib.fm4lzxenc_version.argtypes = []
                if lib.fm4lzxenc_version() == NATIVE_ENC_VERSION:
                    lib.fm4lzx_compress_bound.restype = ctypes.c_size_t
                    lib.fm4lzx_compress_bound.argtypes = [ctypes.c_size_t]
                    lib.fm4lzx_compress.restype = ctypes.c_int
                    lib.fm4lzx_compress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                                                    ctypes.POINTER(ctypes.c_size_t), ctypes.c_int, ctypes.c_int,
                                                    ctypes.c_char_p, ctypes.c_size_t]
                    _native_enc = lib
            except AttributeError:
                pass
    return _native_enc or None


def lzx_compress(data, chain=LZX_CHAIN, nice=LZX_NICE):
    """`data` (1 byte or more) as one FM4 method-21 stream: with the C encoder when it is there (native_encoder()),
    else in Python (lzx_compress_py); the same bytes either way.  None when a frame does not fit LZX's chunk size
    field (never seen; the caller stores the entry)."""
    lib = native_encoder()
    if lib is None or not data:
        return lzx_compress_py(data, chain, nice)
    import ctypes
    if not isinstance(data, bytes):
        data = bytes(data)
    cap = lib.fm4lzx_compress_bound(len(data))
    out = ctypes.create_string_buffer(cap)
    size = ctypes.c_size_t(0)
    err = ctypes.create_string_buffer(256)
    rc = lib.fm4lzx_compress(data, len(data), out, cap, ctypes.byref(size), chain, nice, err, len(err))
    if rc < 0:
        raise LzxError(err.value.decode("ascii", "replace"))
    if rc == 1:
        return None
    return out.raw[:size.value]


def _huffman_lengths(freq, limit):
    """Code lengths (at most `limit` bits) for the counts `freq`; at least two symbols get a code (unused low symbols
    are given a count of 1 when fewer than two are used).  fm4lzxenc.c's huffman_lengths, step for step."""
    freq = list(freq)
    n = len(freq)
    used = sum(1 for f in freq if f)
    i = 0
    while i < n and used < 2:
        if not freq[i]:
            freq[i] = 1
            used += 1
        i += 1
    leaves = sorted((f, s) for s, f in enumerate(freq) if f)
    m = len(leaves)
    weight = [f for f, _ in leaves] + [0] * (m - 1)
    parent = [0] * (2 * m - 1)
    i, j = 0, m
    for k in range(m, 2 * m - 1):
        c = [0, 0]
        for t in (0, 1):
            if i < m and (j >= k or weight[i] <= weight[j]):
                c[t] = i
                i += 1
            else:
                c[t] = j
                j += 1
        weight[k] = weight[c[0]] + weight[c[1]]
        parent[c[0]] = k
        parent[c[1]] = k
    depth = [0] * (2 * m - 1)
    for k in range(2 * m - 3, -1, -1):
        depth[k] = depth[parent[k]] + 1
    bl_count = [0] * (2 * m + 2)
    maxd = 0
    for k in range(m):
        bl_count[depth[k]] += 1
        maxd = max(maxd, depth[k])
    for k in range(maxd, limit, -1):
        while bl_count[k] > 0:
            jj = k - 2
            while bl_count[jj] == 0:
                jj -= 1
            bl_count[k] -= 2
            bl_count[k - 1] += 1
            bl_count[jj + 1] += 2
            bl_count[jj] -= 1
    maxd = min(maxd, limit)
    lens = [0] * n
    idx = 0
    for ln in range(maxd, 0, -1):
        for _ in range(bl_count[ln]):
            lens[leaves[idx][1]] = ln
            idx += 1
    return lens


def _canonical_codes(lens):
    codes = [0] * len(lens)
    code = 0
    for ln in range(1, 17):
        for s, x in enumerate(lens):
            if x == ln:
                codes[s] = code
                code += 1
        code <<= 1
    return codes


class _BitWriter:
    """MSB-first bits into 16-bit little-endian words (fm4lzxenc.c's put_bits / flush_bits)."""

    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.nbits = 0

    def put(self, v, n):
        if not n:
            return
        acc = (self.acc << n) | v
        nb = self.nbits + n
        out = self.out
        while nb >= 16:
            nb -= 16
            w = (acc >> nb) & 0xFFFF
            out.append(w & 0xFF)
            out.append(w >> 8)
        self.acc = acc & ((1 << nb) - 1)
        self.nbits = nb

    def flush(self):
        if self.nbits:
            self.put(0, 16 - self.nbits)


def _write_lengths(bw, new, prev, first, last):
    """One tree section's code lengths new[first:last], delta-coded against prev through its own pre-tree."""
    ops = []
    freq = [0] * PRETREE_SYMS
    x = first
    while x < last:
        if new[x] == 0:
            r = 1
            while x + r < last and new[x + r] == 0:
                r += 1
            if r >= 20:
                k = min(r, 51)
                ops.append((18, k - 20, 0))
                freq[18] += 1
                x += k
                continue
            if r >= 4:
                k = min(r, 19)
                ops.append((17, k - 4, 0))
                freq[17] += 1
                x += k
                continue
        r = 1
        while x + r < last and new[x + r] == new[x]:
            r += 1
        if r >= 4:
            k = min(r, 5)
            z = (prev[x] - new[x]) % 17
            ops.append((19, k - 4, z))
            freq[19] += 1
            freq[z] += 1
            x += k
            continue
        z = (prev[x] - new[x]) % 17
        ops.append((z, 0, 0))
        freq[z] += 1
        x += 1
    plen = _huffman_lengths(freq, 15)
    pcode = _canonical_codes(plen)
    for v in plen:
        bw.put(v, 4)
    for o, ex, z in ops:
        bw.put(pcode[o], plen[o])
        if o == 17:
            bw.put(ex, 4)
        elif o == 18:
            bw.put(ex, 5)
        elif o == 19:
            bw.put(ex, 1)
            bw.put(pcode[z], plen[z])


def _match_len(src, a, b, limit):
    """Bytes src[a:] and src[b:] have in common, up to `limit` (b + limit <= len(src))."""
    if src[a:a + limit] == src[b:b + limit]:
        return limit
    lo, hi = 0, limit
    while hi - lo > 1:
        mid = (lo + hi) >> 1
        if src[a:a + mid] == src[b:b + mid]:
            lo = mid
        else:
            hi = mid
    return lo


def lzx_compress_py(data, chain=LZX_CHAIN, nice=LZX_NICE):
    """`data` as one FM4 method-21 stream, in Python: the reference the C encoder is checked against (fm4lzxenc.c,
    the same rules step for step).  None when a frame does not fit LZX's chunk size field."""
    src = bytes(data)
    n = len(src)
    if n == 0 or n >= 0xFFFFFFF0 or chain < 1 or nice < 3:
        raise LzxError("bad arguments")
    nice = min(nice, _ENC_MAX_MATCH)
    head = [-1] * (1 << 16)
    prev = [-1] * _ENC_WSIZE
    ins = 0
    r = [1, 1, 1]
    extra_bits = EXTRA_BITS
    position_base = POSITION_BASE
    main_prev = [0] * _ENC_MAIN_SYMS
    len_prev = [0] * LENGTH_SYMS
    mask32 = 0xFFFFFFFF

    def insert_upto(upto):
        nonlocal ins
        while ins < upto:
            p = ins
            ins += 1
            if p + 3 <= n:
                h = ((((src[p] << 16) | (src[p + 1] << 8) | src[p + 2]) * 0x9E3779B1) & mask32) >> 16
                prev[p & _ENC_WMASK] = head[h]
                head[h] = p

    def choose(p, frame_end):
        limit = min(frame_end - p, _ENC_MAX_MATCH)
        if limit < 2:
            return (0, 0, -1, 0)
        ml = md = 0
        if limit >= 3 and p + 3 <= n:
            nc = min(nice, limit)
            h = ((((src[p] << 16) | (src[p + 1] << 8) | src[p + 2]) * 0x9E3779B1) & mask32) >> 16
            cand = head[h]
            best, bestd, steps = 2, 0, chain
            while cand >= 0 and steps > 0:
                steps -= 1
                d = p - cand
                if d > _ENC_MAX_OFF:
                    break
                if src[cand + best] == src[p + best]:
                    ln = _match_len(src, cand, p, limit)
                    if ln > best:
                        best, bestd = ln, d
                        if ln >= nc:
                            break
                cand = prev[cand & _ENC_WMASK]
            if best >= 3 and not (best == 3 and bestd > _ENC_TOO_FAR):
                ml, md = best, bestd
        rl = ri = 0
        for i in (0, 1, 2):
            ro = r[i]
            if ro <= p:
                ln = _match_len(src, p - ro, p, limit)
                if ln > rl:
                    rl, ri = ln, i
        rs = rl + (1 if rl >= 3 else 0)
        if rl >= 2 and rs >= ml:
            return (rl, rs, ri, 0)
        if ml >= 3:
            return (ml, ml, -1, md)
        return (0, 0, -1, 0)

    out = bytearray()
    for start in range(0, n, FRAME):
        end = min(start + FRAME, n)
        last = end == n
        # ---- tokens: (main symbol, length symbol or -1, extra bits, extra bit count) ----
        toks = []
        p = start
        while p < end:
            insert_upto(p)
            cur = choose(p, end)
            if cur[0] == 0:
                toks.append((src[p], -1, 0, 0))
                p += 1
                continue
            while cur[0] < nice and p + 1 < end:
                insert_upto(p + 1)
                nxt = choose(p + 1, end)
                if nxt[1] > cur[1]:
                    toks.append((src[p], -1, 0, 0))
                    p += 1
                    cur = nxt
                    continue
                break
            ln, _, rep, dist = cur
            if rep >= 0:
                fmt = rep
                if rep == 1:
                    r[0], r[1] = r[1], r[0]
                elif rep == 2:
                    r[0], r[2] = r[2], r[0]
            else:
                fmt = dist + 2
                r[2] = r[1]
                r[1] = r[0]
                r[0] = dist
            if fmt < 4:
                slot = fmt
            else:
                hb = fmt.bit_length() - 1
                slot = 2 * hb + ((fmt >> (hb - 1)) & 1)
            lh = min(ln - 2, 7)
            eb = extra_bits[slot] if slot > 2 else 0
            toks.append((256 + (slot << 3) + lh, ln - 9 if lh == 7 else -1, fmt - position_base[slot] if eb else 0, eb))
            p += ln
        # ---- the block ----
        mfreq = [0] * _ENC_MAIN_SYMS
        lfreq = [0] * LENGTH_SYMS
        for ms, ls, _, _ in toks:
            mfreq[ms] += 1
            if ls >= 0:
                lfreq[ls] += 1
        mlen = _huffman_lengths(mfreq, 16)
        llen = _huffman_lengths(lfreq, 16)
        mcode = _canonical_codes(mlen)
        lcode = _canonical_codes(llen)
        bw = _BitWriter()
        if start == 0:
            bw.put(0, 1)                 # no Intel E8 translation
        size = end - start
        bw.put(1, 3)                     # verbatim block
        bw.put(size >> 8, 16)
        bw.put(size & 0xFF, 8)
        _write_lengths(bw, mlen, main_prev, 0, 256)
        _write_lengths(bw, mlen, main_prev, 256, _ENC_MAIN_SYMS)
        _write_lengths(bw, llen, len_prev, 0, LENGTH_SYMS)
        main_prev = mlen
        len_prev = llen
        put = bw.put
        for ms, ls, ex, eb in toks:
            put(mcode[ms], mlen[ms])
            if ls >= 0:
                put(lcode[ls], llen[ls])
            if eb:
                put(ex, eb)
        bw.flush()
        cs = len(bw.out)
        if cs == 0 or cs >= (0x10000 if last else 0xFF00):
            return None
        if last:
            out += bytes((0xFF, size >> 8, size & 0xFF))
        out += bytes((cs >> 8, cs & 0xFF))
        out += bw.out
        if last:
            out += b"\0" * 5
    return bytes(out)


class FZip:
    """A Forza .zip archive: PKZIP directory, stored or LZX (method 21) entries."""

    def __init__(self, path):
        if hasattr(path, "read"):
            # an open, seekable file object (e.g. stfs.Stfs.open_entry: a zip inside a package)
            self.path = Path(getattr(path, "name", "stream"))
            self.f = path
            self.zip = zipfile.ZipFile(path)
            return
        self.path = Path(path)
        self.zip = zipfile.ZipFile(self.path)
        self.f = self.path.open("rb")

    def close(self):
        self.zip.close()
        self.f.close()

    def infos(self, patterns=()):
        pats = [p.lower().replace("\\", "/") for p in patterns]
        for info in self.zip.infolist():
            if info.is_dir():
                continue
            name = info.filename.lower()
            if not pats or any(fnmatch.fnmatchcase(name, p) for p in pats):
                yield info

    def raw(self, info):
        """The entry's stored bytes (still compressed for method 21)."""
        self.f.seek(info.header_offset)
        head = self.f.read(30)
        if head[:4] != b"PK\x03\x04":
            raise ValueError(f"{info.filename}: bad local header")
        name_len, extra_len = struct.unpack_from("<HH", head, 26)
        self.f.seek(name_len + extra_len, 1)
        return self.f.read(info.compress_size)

    def read(self, info, check=True, stats=None):
        if isinstance(info, str):
            info = self.find(info)
        data = self.raw(info)
        if info.compress_type == METHOD_LZX:
            data = lzx_decompress(data, info.file_size, stats=stats)
        elif info.compress_type == zipfile.ZIP_DEFLATED:
            data = zlib.decompress(data, -15)
        elif info.compress_type != zipfile.ZIP_STORED:
            raise ValueError(f"{info.filename}: unsupported method {info.compress_type}")
        if len(data) != info.file_size:
            raise ValueError(f"{info.filename}: size {len(data)} != {info.file_size}")
        if check and (zlib.crc32(data) & 0xFFFFFFFF) != info.CRC:
            raise ValueError(f"{info.filename}: CRC-32 mismatch")
        return data

    def find(self, name):
        want = name.lower().replace("\\", "/")
        for info in self.zip.infolist():
            if info.filename.lower() == want:
                return info
        raise KeyError(name)


DOS_TIME, DOS_DATE = 0x0000, 0x4D21          # 2018-09-01 00:00, fixed so output is reproducible


DEFLATE_MIN = 256        # entries this small stay stored (FM4's own zips store their tiny files)
DEFLATE_LEVEL = 6


def deflate_default():
    """Whether write_zip compresses by default: no, unless FM4_ZIP_DEFLATE=1.  FM4 reads a car package's
    Deflate entries (the Boxster S, the 458 Spider and others: garage and races), so the
    car converters ask for it (deflate=True, CAR_PACKAGE_DEFLATE); a track's Deflate package crashed the game as the
    race loaded (Sidewinder, the inflater's fiber handed back to the wrong thread), so everything
    else stays stored (tracks: TRACK_ZIP_METHOD)."""
    return os.environ.get("FM4_ZIP_DEFLATE", "") == "1"


# The car converters' main package zip (fm23car, model3car, hzcar): Deflate unless FM4_ZIP_DEFLATE=0
CAR_PACKAGE_DEFLATE = os.environ.get("FM4_ZIP_DEFLATE", "") != "0"

# The track converters' zips (fm3env, fm3cut, fm1env): FM4's own LZX, or stored with FM4_ZIP_LZX=0. Not Deflate:
# FM4's inflater runs on a fiber that hands back to the thread that opened the entry, and a track's entries are read
# on another thread (Sidewinder crashed so). LZX Sidewinder checked in a race
# by the player; setup's builds follow the same setting, so they stay the dev build's bytes.
TRACK_ZIP_METHOD = 0 if os.environ.get("FM4_ZIP_LZX", "") == "0" else METHOD_LZX


def zip_jobs():
    """How many entries write_zip compresses at once: FM4_JOBS (FM4ever Setup passes 1 to the converters it runs side
    by side, so they don't each take every core), else every logical core."""
    try:
        n = int(os.environ.get("FM4_JOBS", "") or 0)
    except ValueError:
        n = 0
    return max(1, n or os.cpu_count() or 1)


# Entries in flight while write_zip compresses on several threads: at most this many bytes of input waiting
# (besides the zip itself, which is built in memory).
ZIP_WINDOW_BYTES = 256 << 20


def _pack_entry(want, data):
    """(crc, method, version, body) of one entry for write_zip; on any thread (zlib and the C encoder let go of the
    GIL, and the C encoder keeps no state between calls)."""
    crc = zlib.crc32(data) & 0xFFFFFFFF
    method, ver, body = 0, 10, data
    if want == 8 and len(data) > DEFLATE_MIN:
        c = zlib.compressobj(DEFLATE_LEVEL, zlib.DEFLATED, -15)
        packed = c.compress(data) + c.flush()
        if len(packed) < len(data):
            method, ver, body = 8, 20, packed
    elif want == METHOD_LZX and len(data) > LZX_MIN_SIZE:
        packed = lzx_compress(data)
        if packed is not None and len(packed) < len(data):
            method, ver, body = METHOD_LZX, 10, packed
    return crc, method, ver, body


def _packed_entries(entries, want, jobs):
    """(name, data, (crc, method, version, body)) for every entry, in the entries' order; compressed on `jobs` threads
    (a bounded window ahead), so the zip's bytes are the same for any number of them."""
    if jobs <= 1 or want == 0:
        for name, data in entries:
            yield name, data, _pack_entry(want, data)
        return
    from collections import deque
    from concurrent.futures import ThreadPoolExecutor
    if want == METHOD_LZX:
        native_encoder()                           # loaded here, once, before the threads ask for it
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        ahead, waiting = deque(), 0
        for name, data in entries:
            ahead.append((name, data, pool.submit(_pack_entry, want, data)))
            waiting += len(data)
            while len(ahead) > 2 * jobs or (waiting > ZIP_WINDOW_BYTES and len(ahead) > 1):
                n, d, f = ahead.popleft()
                waiting -= len(d)
                yield n, d, f.result()
        while ahead:
            n, d, f = ahead.popleft()
            yield n, d, f.result()


# An SQLite file's header names the library that last wrote it (bytes 96-99, SQLITE_VERSION_NUMBER,
# big-endian; informational only, SQLite reads nothing from it). The converters' Pythons differ (Windows'
# 3.45.3, the Linux bundle's 3.46): the one field made every Linux pack with a database patch differ from
# Windows' (the player's Deck, 65 of 66 FM3 packs, nothing else in them different). Written as Windows'
# value, so Windows' packs (the frozen ones too) keep their bytes and every platform's are the same.
SQLITE_WRITER_VERSION = (3045003).to_bytes(4, "big")


def pinned_sqlite(data):
    """`data` with an SQLite file's writer version as SQLITE_WRITER_VERSION; anything else as it is."""
    if len(data) >= 100 and data[:16] == b"SQLite format 3\x00" and data[96:100] != SQLITE_WRITER_VERSION:
        return bytes(data[:96]) + SQLITE_WRITER_VERSION + bytes(data[100:])
    return data


def write_zip(path, entries, deflate=None, method=None, jobs=None):
    """Write a Forza-layout zip.  `entries`: iterable of (name, bytes).
    Layout as the shipping archives (checked against StringTables_pri_25036.zip): local headers
    version 10, flags 0, no extra field; central records made-by 10 (MS-DOS), one extra field
    0x1123 (4 bytes, little-endian absolute offset of the entry's data); no comment. method: 0
    every entry stored; 8 entries over DEFLATE_MIN bytes as raw Deflate (version 20) when that
    is smaller; 21 entries over LZX_MIN_SIZE bytes as FM4's LZX (version 10, as FM4's own) when
    that is smaller. None: 8 when `deflate` (default deflate_default()) is true, else 0. FM4's
    archive reader takes methods 0, 8 and 21 per entry, reads each entry's data at the 0x1123
    offset, trusts the central sizes and checks no CRC. jobs: entries compressed at once
    (default zip_jobs()); the bytes are the same for any number. An SQLite entry goes in with
    its writer version as SQLITE_WRITER_VERSION (the same bytes on every platform)."""
    entries = ((name, pinned_sqlite(data)) for name, data in entries)
    if method is None:
        if deflate is None:
            deflate = deflate_default()
        method = 8 if deflate else 0
    if method not in (0, 8, METHOD_LZX):
        raise ValueError(f"write_zip: method {method} (0, 8 or 21)")
    want = method
    out = bytearray()
    central = bytearray()
    count = 0
    for name, data, (crc, method, ver, body) in _packed_entries(entries, want, zip_jobs() if jobs is None else jobs):
        nm = name.replace("\\", "/").encode("ascii")
        lho = len(out)
        out += struct.pack("<IHHHHHIIIHH", 0x04034B50, ver, 0, method, DOS_TIME, DOS_DATE, crc, len(body),
                           len(data), len(nm), 0)
        out += nm
        data_off = len(out)
        out += body
        central += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 10, ver, 0, method, DOS_TIME, DOS_DATE, crc,
                               len(body), len(data), len(nm), 8, 0, 0, 0, 0, lho)
        central += nm + struct.pack("<HHI", 0x1123, 4, data_off)
        count += 1
    cd_off = len(out)
    out += central
    out += struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, count, count, len(central), cd_off, 0)
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(out)
    return count


def dir_entries(src_dir):
    """(name, bytes) for every file under src_dir, sorted case-insensitively by path."""
    src = Path(src_dir)
    files = sorted((p for p in src.rglob("*") if p.is_file()),
                   key=lambda p: p.relative_to(src).as_posix().lower())
    for p in files:
        yield p.relative_to(src).as_posix(), p.read_bytes()


def check_layout(path):
    """Re-read a zip we wrote: every entry CRC-checked and its 0x1123 offset pointing at its data."""
    z = FZip(path)
    n = 0
    for info in z.infos():
        z.read(info)
        ext = info.extra
        if len(ext) != 8 or struct.unpack_from("<HH", ext, 0) != (0x1123, 4):
            raise ValueError(f"{info.filename}: 0x1123 extra field missing")
        z.f.seek(info.header_offset)
        head = z.f.read(30)
        nl, el = struct.unpack_from("<HH", head, 26)
        if struct.unpack_from("<I", ext, 4)[0] != info.header_offset + 30 + nl + el:
            raise ValueError(f"{info.filename}: 0x1123 offset does not point at the data")
        n += 1
    z.close()
    return n


def recompress(path, out=None, deflate=True, method=None, check_py=False, include_lzx=False):
    """Rewrite one of our zips (write_zip's layout) with every entry compressed where smaller: Deflate
    (deflate=False: every entry stored, the way back), or method=21 FM4's LZX (method=0 stored): the
    same names, order and bytes. The result is re-read and every entry compared with the original's
    bytes before it replaces the file (or goes to `out`); check_py also decodes every LZX entry with
    the Python decoder. A zip holding LZX entries - FM4's own archives, or one of ours already LZX -
    is left alone unless include_lzx (only for zips this project wrote: the way back from LZX is
    method=0 with include_lzx). Returns (old size, new size), or None when skipped."""
    path = Path(path)
    if method is None:
        method = 8 if deflate else 0
    z = FZip(path)
    infos = list(z.infos())
    if any(i.compress_type == METHOD_LZX for i in infos) and not include_lzx:
        z.close()
        return None
    entries = [(i.filename, z.read(i)) for i in infos]
    n_central = len(z.zip.infolist())
    z.close()
    if not entries or len(entries) != n_central:
        raise ValueError(f"{path}: read {len(entries)} entries of {n_central}: not rewritten")
    dst = Path(out) if out else path.with_name(path.name + ".recompress")
    write_zip(dst, entries, method=method)
    check_layout(dst)
    z = FZip(dst)
    got = [(i.filename, z.read(i)) for i in z.infos()]
    if check_py:
        for i, (name, data) in zip(z.infos(), entries):
            if i.compress_type == METHOD_LZX and lzx_decompress_py(z.raw(i), i.file_size) != data:
                z.close()
                dst.unlink()
                raise ValueError(f"{path}: {name}: the Python decoder reads other bytes")
    z.close()
    if got != entries:
        dst.unlink()
        raise ValueError(f"{path}: the recompressed entries differ from the original's")
    old, new = path.stat().st_size, dst.stat().st_size
    if not out:
        os.replace(dst, path)
    return old, new


def cmd_recompress(args):
    total_old = total_new = done = skipped = 0
    if args.stored and args.lzx:
        raise SystemExit("recompress: --stored or --lzx, not both")
    method = 0 if args.stored else (METHOD_LZX if args.lzx else 8)
    for p in args.zips:
        got = recompress(p, method=method, check_py=args.check_py, include_lzx=args.include_lzx)
        if got is None:
            skipped += 1
            print(f"skipped (LZX entries: an FM4 archive, or ours already LZX; --include-lzx for ours): {p}")
            continue
        done += 1
        total_old += got[0]
        total_new += got[1]
        print(f"{got[0]:13,d} -> {got[1]:13,d}  {p}")
    print(f"{done} recompressed ({total_old:,d} -> {total_new:,d} bytes), {skipped} skipped")


def lzx_check(data, py_encoder=False, py_decoder=True, times=None):
    """One input through the LZX encoder: the C stream (or the Python one without the library) decoded by the C
    decoder and the Python decoder must give `data` back; py_encoder: the Python encoder must give the same bytes.
    Returns the stream (None: not compressible to a valid stream).  `times` (a dict) adds seconds per stage."""
    import time
    t = times if times is not None else {}
    t0 = time.perf_counter()
    enc = lzx_compress(data)
    t["enc"] = t.get("enc", 0.0) + time.perf_counter() - t0
    if enc is None:
        return None
    if native_library() is not None:
        t0 = time.perf_counter()
        if lzx_decompress(enc, len(data)) != data:
            raise LzxError("the C decoder reads other bytes")
        t["dec"] = t.get("dec", 0.0) + time.perf_counter() - t0
    if py_decoder:
        t0 = time.perf_counter()
        if lzx_decompress_py(enc, len(data)) != data:
            raise LzxError("the Python decoder reads other bytes")
        t["pydec"] = t.get("pydec", 0.0) + time.perf_counter() - t0
    if py_encoder:
        t0 = time.perf_counter()
        if lzx_compress_py(data) != enc:
            raise LzxError("the Python encoder writes other bytes than the C one")
        t["pyenc"] = t.get("pyenc", 0.0) + time.perf_counter() - t0
    return enc


def cmd_lzxtest(args):
    import time
    have_c = native_encoder() is not None
    print(f"encoder: {'C (fm4native)' if have_c else 'Python (no fm4native)'}; "
          f"decoders: {'C + ' if native_library() else ''}{'Python' if not args.no_py_decoder else ''}")
    tot = {"n": 0, "lzx": 0, "in": 0, "out": 0, "stored_out": 0, "py_n": 0, "py_in": 0, "bad": 0}
    times = {}
    t_start = time.perf_counter()
    for p in args.zips:
        z = FZip(p)
        zin = zout = zold = 0
        for info in z.infos():
            data = z.read(info)
            tot["n"] += 1
            if len(data) > LZX_MIN_SIZE:
                zold += info.compress_size
            if len(data) <= LZX_MIN_SIZE:
                tot["stored_out"] += len(data)
                continue
            py_enc = args.py_encoder_mb > 0 and len(data) <= args.py_encoder_mb * 2 ** 20
            try:
                enc = lzx_check(data, py_encoder=py_enc, py_decoder=not args.no_py_decoder, times=times)
            except LzxError as e:
                tot["bad"] += 1
                print(f"FAIL {p} {info.filename}: {e}")
                continue
            if py_enc:
                tot["py_n"] += 1
                tot["py_in"] += len(data)
            size = len(enc) if enc is not None and len(enc) < len(data) else len(data)
            tot["lzx"] += 1
            tot["in"] += len(data)
            tot["out"] += size
            zin += len(data)
            zout += size
        z.close()
        print(f"{zin:13,d} -> {zout:13,d} ({100.0 * zout / max(zin, 1):5.1f} %; as the zip has them "
              f"{100.0 * zold / max(zin, 1):5.1f} %)  {p}")
    mb = tot["in"] / 2 ** 20

    def rate(key, amount=mb):
        return f"{amount / times[key]:.1f} MB/s" if times.get(key) else "-"
    print(f"{tot['n']} entries, {tot['lzx']} over {LZX_MIN_SIZE} bytes: {tot['in']:,d} -> {tot['out']:,d} bytes "
          f"({100.0 * tot['out'] / max(tot['in'], 1):.1f} %), {tot['bad']} failed; {time.perf_counter() - t_start:.0f} s")
    print(f"  encoder {rate('enc')}, C decoder {rate('dec')}, Python decoder {rate('pydec')}, "
          f"Python encoder {rate('pyenc', tot['py_in'] / 2 ** 20)} ({tot['py_n']} entries compared byte for byte)")
    return 1 if tot["bad"] else 0


def cmd_lzxselftest(args):
    """C encoder against the Python one, and both decoders, on made-up inputs (ctest fm4ever_setup_lzx_native)."""
    import random
    if native_encoder() is None or native_library() is None:
        print("lzxselftest: fm4native (with the LZX encoder) not found: set FM4_NATIVE_LIB")
        return 1
    rnd = random.Random(218)
    cases = [bytes([0]) * 300, bytes(range(256)) * 3, b"ab" * 40000, bytes(0x8000), bytes(0x18000),
             bytes(rnd.getrandbits(8) for _ in range(70000))]
    words = [bytes(rnd.getrandbits(8) for _ in range(rnd.randint(2, 12))) for _ in range(60)]
    for _ in range(args.count):
        size = rnd.choice([257, 1000, 0x7FFF, 0x8000, 0x8001, 50000, 0x10000, 140000, 300000])
        buf = bytearray()
        while len(buf) < size:
            k = rnd.random()
            if k < 0.5:
                buf += rnd.choice(words)
            elif k < 0.7 and len(buf) > 8:
                d = rnd.randint(1, min(len(buf), 140000))
                ln = rnd.randint(2, 300)
                for _j in range(ln):
                    buf.append(buf[-d])
            elif k < 0.8:
                buf += bytes([rnd.getrandbits(8)]) * rnd.randint(1, 600)
            else:
                buf += bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 40)))
        cases.append(bytes(buf[:size]))
    bad = 0
    for i, data in enumerate(cases):
        try:
            enc = lzx_check(data, py_encoder=True, py_decoder=True)
            if enc is None:
                raise LzxError("no stream")
        except LzxError as e:
            bad += 1
            print(f"FAIL case {i} ({len(data)} bytes): {e}")
    print(f"lzxselftest: {len(cases) - bad} of {len(cases)} inputs OK (C = Python encoder, both decoders read them back)")
    # write_zip on several threads gives the zip it writes on one, for every method
    import tempfile
    ents = [(f"e{i:03d}.bin", d) for i, d in enumerate(cases)]
    with tempfile.TemporaryDirectory() as t:
        for m in (0, 8, METHOD_LZX):
            a, b = Path(t) / f"one{m}.zip", Path(t) / f"many{m}.zip"
            write_zip(a, iter(ents), method=m, jobs=1)
            write_zip(b, iter(ents), method=m, jobs=5)
            if a.read_bytes() != b.read_bytes():
                bad += 1
                print(f"FAIL write_zip method {m}: 5 threads wrote other bytes than 1")
    print("lzxselftest: write_zip on 5 threads " + ("FAILED" if bad else "= on 1, methods 0, 8 and 21"))
    return 1 if bad else 0


def cmd_create(args):
    n = write_zip(args.zip, dir_entries(args.src_dir))
    checked = check_layout(args.zip)
    print(f"{args.zip}: {n} entries written, {checked} re-read (CRC-32 and 0x1123 offsets checked)")


def cmd_list(args):
    z = FZip(args.zip)
    total_c = total_u = count = 0
    for info in z.infos(args.patterns):
        print(f"{info.compress_type:3d} {info.compress_size:11,d} {info.file_size:11,d} "
              f"{info.CRC:08X}  {info.filename}")
        total_c += info.compress_size
        total_u += info.file_size
        count += 1
    print(f"{count} entries, {total_c:,d} -> {total_u:,d} bytes")


def cmd_test(args):
    z = FZip(args.zip)
    bad = count = 0
    stats = {}
    for info in z.infos(args.patterns):
        count += 1
        try:
            z.read(info, stats=stats)
        except (LzxError, ValueError) as e:
            bad += 1
            print(f"FAIL {info.filename}: {e}")
    names = {1: "verbatim", 2: "aligned", 3: "uncompressed", "intel": "entries with E8 translation"}
    summary = ", ".join(f"{names.get(k, k)} {v}" for k, v in sorted(stats.items(), key=str))
    print(f"{count - bad} of {count} entries OK ({summary})")
    return 1 if bad else 0


def cmd_extract(args):
    z = FZip(args.zip)
    out_dir = Path(args.out_dir)
    count = 0
    for info in z.infos(args.patterns):
        target = out_dir / info.filename
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(z.read(info))
        count += 1
        if not args.quiet:
            print(f"  {info.filename}  {info.file_size:,d} bytes")
    print(f"{count} entries extracted, CRC-32 verified")


def cmd_cat(args):
    z = FZip(args.zip)
    sys.stdout.buffer.write(z.read(args.entry))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list")
    p.add_argument("zip")
    p.add_argument("patterns", nargs="*")
    p.set_defaults(fn=cmd_list)
    p = sub.add_parser("test")
    p.add_argument("zip")
    p.add_argument("patterns", nargs="*")
    p.set_defaults(fn=cmd_test)
    p = sub.add_parser("extract")
    p.add_argument("zip")
    p.add_argument("out_dir")
    p.add_argument("patterns", nargs="*")
    p.add_argument("-q", "--quiet", action="store_true")
    p.set_defaults(fn=cmd_extract)
    p = sub.add_parser("cat")
    p.add_argument("zip")
    p.add_argument("entry")
    p.set_defaults(fn=cmd_cat)
    p = sub.add_parser("create")
    p.add_argument("zip")
    p.add_argument("src_dir")
    p.set_defaults(fn=cmd_create)
    p = sub.add_parser("recompress")
    p.add_argument("zips", nargs="+")
    p.add_argument("--stored", action="store_true", help="the way back: every entry stored (method 0)")
    p.add_argument("--lzx", action="store_true", help="FM4's LZX (method 21) instead of Deflate")
    p.add_argument("--include-lzx", action="store_true",
                   help="also rewrite zips that hold LZX entries (only zips this project wrote, never FM4's own)")
    p.add_argument("--check-py", action="store_true", help="also decode every LZX entry with the Python decoder")
    p.set_defaults(fn=cmd_recompress)
    p = sub.add_parser("lzxtest", help="the LZX encoder: C against Python, both decoders, on every entry")
    p.add_argument("zips", nargs="+")
    p.add_argument("--py-encoder-mb", type=float, default=0.0,
                   help="also run the Python encoder on entries up to this many MB and compare its bytes with the C's")
    p.add_argument("--no-py-decoder", action="store_true", help="skip the Python decoder (slow)")
    p.set_defaults(fn=cmd_lzxtest)
    p = sub.add_parser("lzxselftest", help="the LZX encoder's C against its Python on made-up inputs (ctest)")
    p.add_argument("count", nargs="?", type=int, default=24)
    p.set_defaults(fn=cmd_lzxselftest)
    args = ap.parse_args()
    return args.fn(args) or 0


if __name__ == "__main__":
    sys.exit(main())
