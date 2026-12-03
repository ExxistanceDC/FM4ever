#!/usr/bin/env python3
"""Forza Motorsport 3 engine sound banks (FMOD .fsb) -> the FSB4 form Forza Motorsport 4 plays.

    python fsb3to4.py info <bank.fsb> [--frames]   headers, samples, XMA packets of one bank
    python fsb3to4.py convert <in.fsb> <out.fsb>   FSB3 (XMA1) or FM3's FSB4 (XMA2) -> FM4's FSB4
    python fsb3to4.py check [--fm3 DIR] [--fm4 DIR] [--out-json FILE]
        the self-check: (1) re-pack every XMA2 sample of FM4's disc banks and of FM3's FSB4 banks
        and compare with the shipped bytes, (2) convert every FM3 bank, parse the result back and
        compare it with its source, (3) compare each converted FM3 bank with FM4's bank of the
        same name, field by field

Stdlib only.  The layouts below are verified on every bank of FM4's disc 1 (359 FSB4) and of FM3
(66 FSB3, 59 FSB4); has the evidence.

FSB3 (FM3, 66 banks): 24-byte header "FSB3", u32 samples, u32 sample-header bytes, u32 data bytes,
u32 version 0x00030001, u32 flags (0, or 2 = only the first sample has a full header).  Full
sample header: u16 size, char name[30], u32 samples, u32 bytes, u32 loop start, u32 loop end,
u32 mode (0x01100020 = XMA | 0x00100000 | mono), u32 frequency, u16 volume, u16 pan, u16 priority,
u16 channels, f32 min / max distance, u32 + u16 + u16 (0), then the XMA block: u32 loop start bit
(32), u32 loop end bit, u8-in-u32 subframes (end << 4 | skip 3), u32 seek bytes, then u32 1,
u32 n = packets, u32 seek[n] (sample number at each packet's first frame).  A basic header is
u32 samples, u32 bytes and the XMA block.  Then the data (31 of the 67 banks first pad the
headers to 16 bytes).
The packets are XMA1: 2048 bytes, 32-bit header = 4-bit sequence number (packet % 16), 2 bits
(2 = a frame starts here, 0 = none), 15-bit offset of the first frame starting here (0x4000 when
none), 11 bits 0.

FSB4 (FM4, and 59 of FM3's banks): 48-byte header "FSB4", the same four u32, version 0x00040000,
flags (FM4 0x40, FM3 0x20), 8 bytes (FM4: a per-bank value; FM3: 0), 16-byte hash.  Every sample
has a full header laid out as FSB3's, except: mode 0x01000000 in FM4 (FM3's FSB4 0x01100020), the
u32 after the distances = the header's size in FM4 (0 in FM3), priority 128, and the XMA block
u32 0, 0, 0, u32 seek bytes, then u32 1, u32 m, u32 seek[m - 2] (sample number at the first frame
of packets 0, 16, 32, ...), u32 total = 512 * frames.  The headers end padded to 32 bytes.  The
packets are XMA2: 6-bit count of frames starting in the packet, 15-bit first-frame offset, 3-bit
1, 8-bit skip 0; a packet where no frame starts is 0x03FFF800.  Frames never cross a 16-packet
(32 KiB) block, and at most 63 start in one packet: the rest of the block / packet is 1 bits.

Both: an XMA frame starts with its 15-bit length in bits; its last bit is 1 when another frame
starts in the same packet.  A frame is 512 samples per channel; the first 384 decoded samples
are the codec's delay, so sample s of the sound is decoded sample s + 384.  FSB3 stores its loop
end as the bit where the loop-end frame starts plus a subframe (128 samples); FSB4 stores only
samples (loop end = length - 1, and the length ends in the last frame).

The conversion keeps every frame's bits (the audio) and rewrites only what describes them: the
FSB headers, the seek tables and, for FSB3, the packet layout (XMA1 -> XMA2 headers, frames laid
out in FM4's 16-packet blocks, the "another frame in this packet" bit set for that layout).
"""
import argparse
import glob
import hashlib
import json
import os
import struct
import sys
from collections import Counter, OrderedDict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PACKET = 2048
PAYLOAD_BITS = (PACKET - 4) * 8          # 16352 bits of frames per packet
BLOCK_PACKETS = 16                       # XMA2 block: FM4's seek points and the frames' boundary
MAX_FRAMES_PER_PACKET = 63               # XMA2's 6-bit count; FM4's encoder starts a new packet then
SAMPLES_PER_FRAME = 512
CODEC_DELAY = 384                        # decoded samples before sample 0 (FSB3 loop start skip 3)
FSB4_VERSION = 0x00040000
FSB3_VERSION = 0x00030001
FM4_BANK_FLAGS = 0x40                    # FM4's 359 disc banks
FM4_SAMPLE_MODE = 0x01000000             # FMOD's XMA flag; FM4's 4,996 disc samples
FM4_PRIORITY = 128
XMA2_NO_FRAME = 0x03FFF800               # FM4's header of a packet where no frame starts


class FsbError(ValueError):
    pass


# ----------------------------------------------------------------------------------------------
# Bits

class Bits:
    """Read access to the frame payload of a sample's packets (the 2044 bytes after each header,
    concatenated: payload bit p is in packet p // PAYLOAD_BITS)."""

    def __init__(self, data):
        if len(data) % PACKET:
            raise FsbError(f"sample data of {len(data)} bytes is not whole 2048-byte packets")
        self.packets = len(data) // PACKET
        self.headers = [struct.unpack_from(">I", data, k * PACKET)[0] for k in range(self.packets)]
        self.payload = b"".join(data[k * PACKET + 4:(k + 1) * PACKET] for k in range(self.packets))
        self.nbits = len(self.payload) * 8

    def read(self, pos, n):
        if pos < 0 or pos + n > self.nbits:
            raise FsbError(f"bit read {pos}+{n} outside {self.nbits}")
        b0, b1 = pos // 8, (pos + n + 7) // 8
        v = int.from_bytes(self.payload[b0:b1], "big")
        return (v >> (b1 * 8 - pos - n)) & ((1 << n) - 1)

    def all_ones(self, a, b):
        while a < b:
            n = min(b - a, 4096)
            if self.read(a, n) != (1 << n) - 1:
                return False
            a += n
        return True


class BitWriter:
    def __init__(self):
        self.buf = bytearray()
        self.acc = 0
        self.n = 0

    def write(self, value, nbits):
        self.acc = (self.acc << nbits) | value
        self.n += nbits
        k = self.n // 8
        if k:
            self.buf += (self.acc >> (self.n - 8 * k)).to_bytes(k, "big")
            self.n -= 8 * k
            self.acc &= (1 << self.n) - 1

    def ones(self, nbits):
        while nbits:
            k = min(nbits, 4096)
            self.write((1 << k) - 1, k)
            nbits -= k

    @property
    def bits(self):
        return len(self.buf) * 8 + self.n


# ----------------------------------------------------------------------------------------------
# XMA packets

def packet_variant(headers):
    """'xma1' or 'xma2' from the packet headers (see the module notes); raises on anything else."""
    x1 = all((h & 0x7FF) == 0 and (h >> 28) == k % 16 and
             (((h >> 26) & 3) == 2 and ((h >> 11) & 0x7FFF) < PAYLOAD_BITS or
              ((h >> 26) & 3) == 0 and ((h >> 11) & 0x7FFF) >= PAYLOAD_BITS)
             for k, h in enumerate(headers))
    if x1:
        return "xma1"
    x2 = all(h == XMA2_NO_FRAME or (((h >> 8) & 7) == 1 and (h & 0xFF) == 0 and (h >> 26) > 0 and
                                    ((h >> 11) & 0x7FFF) < PAYLOAD_BITS) for h in headers)
    if x2:
        return "xma2"
    raise FsbError("packet headers are neither XMA1 nor single-stream XMA2: "
                   + " ".join(f"{h:08X}" for h in headers[:4]))


def first_frame(h, variant):
    """The first frame offset (payload bits) a packet header gives, or None when no frame starts."""
    off = (h >> 11) & 0x7FFF
    if variant == "xma2" and h == XMA2_NO_FRAME:
        return None
    return off if off < PAYLOAD_BITS else None


class Frames:
    """The frames of one sample: walk every packet from its header's first-frame offset, follow the
    15-bit lengths, stop after a frame whose last bit is 0 (no other frame starts in this packet).
    Checks that each packet's walk starts where the previous frame ended (or, in XMA2, that the gap
    is 1-bit padding up to a block boundary) and, for XMA2, the headers' frame counts."""

    def __init__(self, data):
        self.bits = b = Bits(data)
        self.variant = packet_variant(b.headers)
        self.frames = []          # (payload bit position, length)
        self.per_packet = []
        self.crosses_block = 0    # frames running over a 16-packet boundary (XMA1 only)
        prev_end = None
        for k, h in enumerate(b.headers):
            off = first_frame(h, self.variant)
            n = 0
            if off is not None:
                pos = k * PAYLOAD_BITS + off
                if prev_end is not None and prev_end != pos:
                    # XMA2 pads with 1 bits to the next block, or to the next packet after 63 frames
                    # (the most its 6-bit count can say)
                    blk = off == 0 and (k % BLOCK_PACKETS == 0 or self.per_packet[-1] == MAX_FRAMES_PER_PACKET)
                    if not (self.variant == "xma2" and blk and prev_end < pos and b.all_ones(prev_end, pos)):
                        raise FsbError(f"packet {k}: first frame at {off}, the previous frame ends at "
                                       f"{prev_end - k * PAYLOAD_BITS}")
                while True:
                    length = b.read(pos, 15)
                    if length in (0, 0x7FFF) or length < 16:
                        raise FsbError(f"packet {k}: padding where a frame should start (bit {pos % PAYLOAD_BITS})")
                    if pos + length > b.nbits:
                        raise FsbError(f"packet {k}: frame of {length} bits runs past the data")
                    self.frames.append((pos, length))
                    n += 1
                    if (pos // (PAYLOAD_BITS * BLOCK_PACKETS)) != ((pos + length - 1) // (PAYLOAD_BITS * BLOCK_PACKETS)):
                        self.crosses_block += 1
                    more = b.read(pos + length - 1, 1)
                    pos += length
                    if not more:
                        break
                    if pos // PAYLOAD_BITS != k:
                        raise FsbError(f"packet {k}: a frame says another starts in this packet, but it would start in the next")
                prev_end = pos
            elif prev_end is not None and prev_end < (k + 1) * PAYLOAD_BITS and k < b.packets - 1 and \
                    not (self.variant == "xma2" and b.all_ones(max(prev_end, k * PAYLOAD_BITS), (k + 1) * PAYLOAD_BITS)):
                # no frame starts here: the previous frame must run through this packet (or, in
                # XMA2, the packet is the 1-bit padding before the next block)
                raise FsbError(f"packet {k}: no frame starts here, but the previous frame ended at "
                               f"{prev_end - k * PAYLOAD_BITS}")
            self.per_packet.append(n)
        if not self.frames:
            raise FsbError("no frames")
        self.end = self.frames[-1][0] + self.frames[-1][1]
        if self.variant == "xma2":
            counts = [h >> 26 if h != XMA2_NO_FRAME else 0 for h in b.headers]
            if counts != self.per_packet:
                raise FsbError("XMA2 frame counts of the headers differ from the frames found")
            if self.crosses_block:
                raise FsbError(f"{self.crosses_block} XMA2 frame(s) cross a 16-packet block")

    def frame_bits(self, i):
        """The bits of frame i without its last bit (the 'another frame in this packet' flag)."""
        pos, length = self.frames[i]
        return self.bits.read(pos, length - 1)

    def frames_before_packet(self, k):
        return sum(self.per_packet[:k])

    def abs_bit(self, payload_pos):
        """Payload bit -> bit of the sample data counting the packet headers (FSB3's loop bits)."""
        return (payload_pos // PAYLOAD_BITS) * PACKET * 8 + 32 + payload_pos % PAYLOAD_BITS


def pack_xma2(frames):
    """Lay out frames (bits without the last flag bit, length incl. it) as FM4's encoder does:
    consecutive, never across a 16-packet block (the rest of the block is 1 bits), packets padded
    with 1 bits.  Returns (packet bytes, frames starting per packet)."""
    block_bits = PAYLOAD_BITS * BLOCK_PACKETS
    starts = []
    in_packet = Counter()
    pos = 0
    for _, length in frames:
        if in_packet[pos // PAYLOAD_BITS] == MAX_FRAMES_PER_PACKET:
            pos = (pos // PAYLOAD_BITS + 1) * PAYLOAD_BITS
        blk = pos // block_bits
        if pos + length > (blk + 1) * block_bits:
            pos = (blk + 1) * block_bits
        starts.append(pos)
        in_packet[pos // PAYLOAD_BITS] += 1
        pos += length
    npk = (pos + PAYLOAD_BITS - 1) // PAYLOAD_BITS
    per = [0] * npk
    first = [None] * npk
    for s in starts:
        k = s // PAYLOAD_BITS
        per[k] += 1
        if first[k] is None:
            first[k] = s % PAYLOAD_BITS
    w = BitWriter()
    for i, ((value, length), s) in enumerate(zip(frames, starts)):
        if s > w.bits:
            w.ones(s - w.bits)
        more = 1 if i + 1 < len(starts) and starts[i + 1] // PAYLOAD_BITS == s // PAYLOAD_BITS else 0
        w.write((value << 1) | more, length)
    w.ones(npk * PAYLOAD_BITS - w.bits)
    payload = bytes(w.buf)
    out = bytearray()
    for k in range(npk):
        h = XMA2_NO_FRAME if per[k] == 0 else (per[k] << 26) | (first[k] << 11) | (1 << 8)
        out += struct.pack(">I", h) + payload[k * (PACKET - 4):(k + 1) * (PACKET - 4)]
    return bytes(out), per


def fsb4_seek(per_packet, nframes):
    """FM4's seek table: the sample number at the first frame of every 16th packet, then the total."""
    ent = [SAMPLES_PER_FRAME * sum(per_packet[:k]) for k in range(0, len(per_packet), BLOCK_PACKETS)]
    return ent + [SAMPLES_PER_FRAME * nframes]


# ----------------------------------------------------------------------------------------------
# FSB banks

class Sample:
    __slots__ = ("name", "length", "comp", "loop_start", "loop_end", "mode", "freq", "volume", "pan",
                 "priority", "channels", "min_dist", "max_dist", "var", "xma", "seek", "basic", "size", "data")


def _u32s(b):
    return list(struct.unpack(f"<{len(b) // 4}I", b[:len(b) // 4 * 4]))


class Bank:
    """A parsed FSB3 or FSB4 bank (the subset of the format Forza's engine banks use)."""

    def __init__(self, data, name="?"):
        self.name = name
        if len(data) < 24:
            raise FsbError("too short")
        self.magic = data[:4]
        if self.magic == b"FSB3":
            hs = 24
        elif self.magic == b"FSB4":
            hs = 48
        else:
            raise FsbError(f"not FSB3/FSB4 ({data[:4]!r})")
        n, shs, ds, self.version, self.flags = struct.unpack_from("<IIIII", data, 4)
        if self.magic == b"FSB3" and (self.version != FSB3_VERSION or self.flags & ~2):
            raise FsbError(f"FSB3 version {self.version:#x} flags {self.flags:#x} not handled")
        if self.magic == b"FSB4" and (self.version != FSB4_VERSION or self.flags not in (0x20, 0x40)):
            raise FsbError(f"FSB4 version {self.version:#x} flags {self.flags:#x} not handled")
        self.extra = data[24:48] if self.magic == b"FSB4" else b""
        self.samples = []
        o = hs
        for i in range(n):
            s = Sample()
            if self.magic == b"FSB3" and self.flags & 2 and i > 0:
                # a basic header: the first sample's fields, no name and no loop (the XMA loop bits
                # give it: loop_of_xma1)
                f0 = self.samples[0]
                s.basic = True
                s.length, s.comp = struct.unpack_from("<II", data, o)
                ext_off = o + 8
                for k in ("mode", "freq", "volume", "pan", "priority", "channels", "min_dist", "max_dist", "var"):
                    setattr(s, k, getattr(f0, k))
                s.name = f"sample_{i:02d}"
                s.loop_start, s.loop_end = 0, None
            else:
                s.basic = False
                s.size = struct.unpack_from("<H", data, o)[0]
                s.name = data[o + 2:o + 32].split(b"\0")[0].decode("latin-1")
                (s.length, s.comp, s.loop_start, s.loop_end, s.mode, s.freq) = struct.unpack_from("<IIIIIi", data, o + 32)
                s.volume, s.pan, s.priority, s.channels = struct.unpack_from("<HhHH", data, o + 56)
                s.min_dist, s.max_dist = struct.unpack_from("<ff", data, o + 64)
                s.var = struct.unpack_from("<iHh", data, o + 72)
                ext_off = o + 80
            if s.mode & 0x01000000 == 0:
                raise FsbError(f"sample {i}: mode {s.mode:#x} is not XMA")
            a, b, c, sk = struct.unpack_from("<IIII", data, ext_off)
            tab = _u32s(data[ext_off + 16:ext_off + 16 + sk])
            if self.magic == b"FSB3":
                if not tab or tab[0] != 1 or sk != 8 + 4 * tab[1]:
                    raise FsbError(f"sample {i}: FSB3 XMA block {a, b, c, sk} {tab[:3]} not understood")
                s.xma = {"loop_start_bit": a, "loop_end_bit": b, "subframes": c}
                s.seek = tab[2:]
            else:
                if (a, b, c) != (0, 0, 0) or sk and (tab[0] != 1 or sk != 4 + 4 * tab[1]):
                    raise FsbError(f"sample {i}: FSB4 XMA block {a, b, c, sk} {tab[:3]} not understood")
                s.xma = {}
                s.seek = tab[2:] if sk else []
            ext_len = 16 + sk
            if s.basic:
                s.size = 8 + ext_len
            elif s.size != 80 + ext_len:
                raise FsbError(f"sample {i}: header size {s.size} != 80 + XMA block {ext_len}")
            o += s.size
            self.samples.append(s)
        self.header_pad = hs + shs - o
        if not 0 <= self.header_pad < 32:
            raise FsbError(f"sample headers end at {o}, data starts at {hs + shs}")
        self.data_offset = hs + shs
        if self.data_offset + ds != len(data) or sum(s.comp for s in self.samples) != ds:
            raise FsbError(f"data size {ds} / file size {len(data)} do not add up")
        p = self.data_offset
        for s in self.samples:
            s.data = data[p:p + s.comp]
            p += s.comp

    @classmethod
    def read(cls, path):
        return cls(Path(path).read_bytes(), Path(path).name)


def loop_of_xma1(s, fr):
    """(loop start, loop end) in samples from FSB3's XMA loop bits, checked against the frames."""
    x = s.xma
    starts = [fr.abs_bit(p) for p, _ in fr.frames]
    if x["loop_start_bit"] != starts[0] or x["subframes"] & 15 != 3:
        raise FsbError(f"loop start bit {x['loop_start_bit']} / skip {x['subframes'] & 15}: not the first frame + 384")
    if x["loop_end_bit"] not in starts:
        raise FsbError(f"loop end bit {x['loop_end_bit']} is not where a frame starts")
    fe = starts.index(x["loop_end_bit"])
    end = fe * SAMPLES_PER_FRAME + ((x["subframes"] >> 4) + 1) * 128 - CODEC_DELAY
    return 0, end - 1, fe


def convert_sample(s, notes, idx):
    """One sample -> (FM4 sample header bytes, packet data)."""
    fr = Frames(s.data)
    if fr.variant == "xma1":
        lst, lend, fe = loop_of_xma1(s, fr)
        if s.basic:
            s.loop_start, s.loop_end = lst, lend
        elif (s.loop_start, s.loop_end) != (lst, lend):
            raise FsbError(f"sample {idx}: loop {s.loop_start}-{s.loop_end} != XMA loop bits {lst}-{lend}")
        if s.seek != [SAMPLES_PER_FRAME * fr.frames_before_packet(k) for k in range(fr.bits.packets)]:
            raise FsbError(f"sample {idx}: FSB3 seek table differs from the frames found")
        if fe != len(fr.frames) - 1:
            notes.append(f"sample {idx}: {len(fr.frames) - 1 - fe} frame(s) after the loop-end frame, kept")
        data, per = pack_xma2([(fr.frame_bits(i), ln) for i, (_, ln) in enumerate(fr.frames)])
        nframes = len(fr.frames)
    else:
        if s.seek and s.seek != fsb4_seek(fr.per_packet, len(fr.frames)):
            raise FsbError(f"sample {idx}: FSB4 seek table differs from the frames found")
        data, per, nframes = s.data, fr.per_packet, len(fr.frames)
    if s.channels not in (1, 2):
        raise FsbError(f"sample {idx}: {s.channels} channels (only single-stream XMA is handled)")
    seek = fsb4_seek(per, nframes)
    tab = [1, len(seek) + 1] + seek
    size = 80 + 16 + 4 * len(tab)
    name = s.name[:-4] if s.name.lower().endswith(".wav") else s.name
    nb = name.encode("latin-1")[:29]
    hdr = struct.pack("<H30sIIIIIiHhHHffiHh", size, nb, s.length, len(data), s.loop_start, s.loop_end,
                      FM4_SAMPLE_MODE, s.freq, s.volume, s.pan, FM4_PRIORITY, s.channels,
                      s.min_dist, s.max_dist, size, 0, 0)
    hdr += struct.pack("<IIII", 0, 0, 0, 4 * len(tab)) + struct.pack(f"<{len(tab)}I", *tab)
    assert len(hdr) == size
    return hdr, data, fr


def convert(data, name="?"):
    """FSB3 / FM3's FSB4 bank bytes -> (FM4-form FSB4 bank bytes, notes)."""
    bank = Bank(data, name)
    notes = []
    hdrs, body = [], []
    for i, s in enumerate(bank.samples):
        h, d, _ = convert_sample(s, notes, i)
        hdrs.append(h)
        body.append(d)
    hb = b"".join(hdrs)
    pad = (-(48 + len(hb))) % 32
    db = b"".join(body)
    if bank.magic == b"FSB4":
        guid = bank.extra[8:]               # FM3's own 16-byte value
    else:
        guid = hashlib.md5(hb + db).digest()
    out = b"FSB4" + struct.pack("<IIIII", len(bank.samples), len(hb) + pad, len(db), FSB4_VERSION, FM4_BANK_FLAGS)
    out += bytes(8) + guid + hb + bytes(pad) + db
    return out, notes


# ----------------------------------------------------------------------------------------------
# Commands

def cmd_info(args):
    bank = Bank.read(args.bank)
    print(f"{args.bank}: {bank.magic.decode()} version {bank.version:#010x} flags {bank.flags:#x}, "
          f"{len(bank.samples)} samples, data at {bank.data_offset:#x} (header pad {bank.header_pad})"
          + (f", extra {bank.extra[:8].hex()} hash {bank.extra[8:].hex()}" if bank.extra else ""))
    for i, s in enumerate(bank.samples):
        fr = Frames(s.data)
        loop = f"{s.loop_start}-{s.loop_end}" if s.loop_end is not None else "(basic: from XMA bits)"
        if fr.variant == "xma1":
            lst, lend, fe = loop_of_xma1(s, fr)
            loop += f" [XMA bits: {lst}-{lend}, end frame {fe}]"
        print(f"  {i:2} {s.name[:29]:29} {s.length:7} samples {s.freq:5} Hz ch {s.channels} {s.comp:7} bytes "
              f"{fr.bits.packets:3} packets {len(fr.frames):4} frames {fr.variant} loop {loop} mode {s.mode:#010x} "
              f"pri {s.priority} var {s.var[0]} hdr {s.size}{' basic' if s.basic else ''}")
        if args.frames:
            print(f"     frames per packet {fr.per_packet}; seek {s.seek[:8]}{' ...' if len(s.seek) > 8 else ''}; "
                  f"frames over a block boundary {fr.crosses_block}")
    return 0


def cmd_convert(args):
    data = Path(args.src).read_bytes()
    out, notes = convert(data, Path(args.src).name)
    back = Bank(out, Path(args.dst).name)
    Path(args.dst).parent.mkdir(parents=True, exist_ok=True)
    Path(args.dst).write_bytes(out)
    print(f"{args.src} ({data[:4].decode()}, {len(data):,} bytes) -> {args.dst} (FSB4, {len(out):,} bytes, "
          f"{len(back.samples)} samples)")
    for n in notes:
        print("  " + n)
    return 0


def fm3_banks(fm3):
    fm3 = Path(fm3)
    return sorted(glob.glob(str(fm3 / "disc1" / "Media" / "Audio" / "cars" / "Engines" / "Soundbanks" / "*" / "*.fsb"))
                  + glob.glob(str(fm3 / "packs" / "*" / "[Mm]edia" / "[Aa]udio" / "[Cc]ars" / "Engines" / "Soundbanks" / "*" / "*.fsb")))


def fm4_banks(fm4):
    return sorted(glob.glob(str(Path(fm4) / "media" / "audio" / "cars" / "Engines" / "soundbanks" / "*" / "*.fsb")))


def check_roundtrip(src, out, facts):
    """Compare a converted bank with its source: every frame's bits, lengths, loops, rates.
    Returns the problems; counts where the loop end lies (facts)."""
    a, b = Bank(src), Bank(out)
    probs = []
    if len(a.samples) != len(b.samples):
        return [f"{len(a.samples)} samples -> {len(b.samples)}"]
    for i, (x, y) in enumerate(zip(a.samples, b.samples)):
        fx, fy = Frames(x.data), Frames(y.data)
        if fy.variant != "xma2":
            probs.append(f"sample {i}: output packets are {fy.variant}")
        if len(fx.frames) != len(fy.frames) or any(fx.frames[k][1] != fy.frames[k][1] or fx.frame_bits(k) != fy.frame_bits(k)
                                                    for k in range(len(fx.frames))):
            probs.append(f"sample {i}: frame bits differ")
        lend = x.loop_end if x.loop_end is not None else loop_of_xma1(x, fx)[1]
        for k, u, v in (("length", x.length, y.length), ("loop start", x.loop_start, y.loop_start),
                        ("loop end", lend, y.loop_end), ("frequency", x.freq, y.freq), ("channels", x.channels, y.channels)):
            if u != v:
                probs.append(f"sample {i}: {k} {u} -> {v}")
        if y.seek != fsb4_seek(fy.per_packet, len(fy.frames)):
            probs.append(f"sample {i}: seek table")
        if y.var[0] != y.size or y.mode != FM4_SAMPLE_MODE or y.priority != FM4_PRIORITY:
            probs.append(f"sample {i}: not FM4's header form")
        tail = len(fy.frames) * SAMPLES_PER_FRAME - (y.loop_end + 1)
        facts["loop end in the last frame, as in FM4 (decoded - loop end - 1 = 384..768)"
              if CODEC_DELAY <= tail < CODEC_DELAY + SAMPLES_PER_FRAME else
              "loop end before the last frame (FM3's source has frames after it)"] += 1
    if b.flags != FM4_BANK_FLAGS or (b.data_offset % 32) or b.header_pad != (-(48 + sum(s.size for s in b.samples))) % 32:
        probs.append("bank header not in FM4's form")
    return probs


def cmd_check(args):
    rep = OrderedDict()
    problems = []
    # (1) the XMA2 packer against FMOD's own output
    print("== 1. re-pack every XMA2 sample (FM4 disc, FM3 FSB4) and compare with the shipped bytes")
    c = Counter()
    fm4_invariants = Counter()
    for p in fm4_banks(args.fm4) + [q for q in fm3_banks(args.fm3) if open(q, "rb").read(4) == b"FSB4"]:
        bank = Bank.read(p)
        who = "FM4" if str(Path(p)).lower().startswith(str(Path(args.fm4)).lower()) else "FM3"
        if who == "FM4":
            hs = sum(s.size for s in bank.samples)
            fm4_invariants[("flags", bank.flags)] += 1
            fm4_invariants[("header pad = align 32", bank.header_pad == (-(48 + hs)) % 32)] += 1
        for i, s in enumerate(bank.samples):
            fr = Frames(s.data)
            packed, per = pack_xma2([(fr.frame_bits(k), ln) for k, (_, ln) in enumerate(fr.frames)])
            same = packed == s.data
            c[(who, "identical" if same else "DIFFERENT")] += 1
            if not same:
                problems.append(f"re-pack differs: {p} sample {i}")
            if s.seek:
                c[(who, "seek table = computed", s.seek == fsb4_seek(fr.per_packet, len(fr.frames)))] += 1
            if who == "FM4":
                fm4_invariants[("mode", hex(s.mode))] += 1
                fm4_invariants[("priority", s.priority)] += 1
                fm4_invariants[("u32 after distances = header size", s.var[0] == s.size)] += 1
                fm4_invariants[("loop", "0 .. length-1" if (s.loop_start, s.loop_end) == (0, s.length - 1) else "other")] += 1
                tail = len(fr.frames) * SAMPLES_PER_FRAME - s.length
                fm4_invariants[("decoded - length", tail)] += 1
    for k, v in sorted(c.items(), key=str):
        print(f"  {k}: {v}")
    print("  FM4 header facts:")
    for k, v in sorted(fm4_invariants.items(), key=str):
        print(f"    {k}: {v}")
    rep["repack"] = {" ".join(map(str, k)): v for k, v in c.items()}
    rep["fm4 facts"] = {" ".join(map(str, k)): v for k, v in fm4_invariants.items()}

    # (2) convert every FM3 bank and read it back
    print("== 2. convert every FM3 bank, read it back, compare with the source")
    c = Counter()
    notes_all = []
    conv = {}
    for p in fm3_banks(args.fm3):
        src = Path(p).read_bytes()
        try:
            out, notes = convert(src, Path(p).name)
        except FsbError as e:
            problems.append(f"convert {p}: {e}")
            c[("FAILED",)] += 1
            continue
        facts = Counter()
        probs = check_roundtrip(src, out, facts)
        problems += [f"{Path(p).name}: {x}" for x in probs]
        b = Bank(out)
        c[(src[:4].decode(), "OK" if not probs else "PROBLEMS")] += 1
        c[(src[:4].decode(), "samples")] += len(b.samples)
        for k, v in facts.items():
            c[(src[:4].decode(), k)] += v
        conv[Path(p).name.lower()] = (p, out)
        notes_all += [f"{Path(p).name} {n}" for n in notes]
        if src[:4] == b"FSB3":
            c[("FSB3 packets", "in")] += sum(s.comp // PACKET for s in Bank(src).samples)
            c[("FSB3 packets", "out")] += sum(s.comp // PACKET for s in b.samples)
            c[("FSB3 frames crossing a 16-packet block before conversion",)] += sum(Frames(s.data).crosses_block for s in Bank(src).samples)
    for k, v in sorted(c.items(), key=str):
        if v:
            print(f"  {k}: {v}")
    for n in notes_all:
        print(f"  note: {n}")
    rep["convert"] = {" ".join(map(str, k)): v for k, v in c.items() if v}
    rep["convert notes"] = notes_all

    # (3) converted FM3 bank vs FM4's bank of the same name
    print("== 3. converted FM3 banks against FM4's bank of the same name")
    fm4 = {Path(p).name.lower(): p for p in fm4_banks(args.fm4)}
    c = Counter()
    example = None
    for low, (p, out) in sorted(conv.items()):
        if low not in fm4:
            continue
        a, b = Bank(out), Bank.read(fm4[low])
        c["pairs"] += 1
        c["same sample count" if len(a.samples) == len(b.samples) else "different sample count"] += 1
        if len(a.samples) != len(b.samples):
            continue
        names = [x.name == y.name for x, y in zip(a.samples, b.samples)]
        c["sample names equal" if all(names) else "sample names differ"] += 1
        for x, y in zip(a.samples, b.samples):
            c[f"rate FM3 {x.freq} -> FM4 {y.freq}"] += 1
            c[f"channels FM3 {x.channels} -> FM4 {y.channels}"] += 1
            r = (y.length / y.freq) / (x.length / x.freq)
            c["duration within 1%" if abs(r - 1) < 0.01 else "duration differs by >= 1%"] += 1
            for k, u, v in (("mode", x.mode, y.mode), ("priority", x.priority, y.priority),
                            ("size field", x.var[0] == x.size, y.var[0] == y.size), ("loop start", x.loop_start, y.loop_start),
                            ("loop end = length - 1", x.loop_end == x.length - 1, y.loop_end == y.length - 1),
                            ("volume, pan, distances", (x.volume, x.pan, x.min_dist, x.max_dist),
                             (y.volume, y.pan, y.min_dist, y.max_dist))):
                c[f"{k}: {'equal' if u == v else f'FM3 {u} / FM4 {v}'}"] += 1
        if example is None and Bank(Path(p).read_bytes()).magic == b"FSB3":
            example = (p, fm4[low], a, b)
    for k, v in sorted(c.items()):
        print(f"  {k}: {v}")
    rep["same-name pairs"] = dict(c)
    if example:
        p, q, a, b = example
        print(f"  example: {Path(p).name} converted vs FM4's")
        for i, (x, y) in enumerate(list(zip(a.samples, b.samples))[:3]):
            print(f"    {i}: FM3 {x.name} {x.length} @ {x.freq} {x.comp} B loop {x.loop_start}-{x.loop_end} hdr {x.size} | "
                  f"FM4 {y.name} {y.length} @ {y.freq} {y.comp} B loop {y.loop_start}-{y.loop_end} hdr {y.size}")
    if args.out_json:
        Path(args.out_json).write_text(json.dumps(rep, indent=1) + "\n", encoding="utf-8")
    for p in problems:
        print("PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("bank")
    p.add_argument("--frames", action="store_true")
    p.set_defaults(fn=cmd_info)
    p = sub.add_parser("convert")
    p.add_argument("src")
    p.add_argument("dst")
    p.set_defaults(fn=cmd_convert)
    p = sub.add_parser("check")
    p.add_argument("--fm3", default=str(ROOT / "data" / "fm3"))
    p.add_argument("--fm4", default=str(ROOT / "data" / "extracted" / "disc1"))
    p.add_argument("--out-json")
    p.set_defaults(fn=cmd_check)
    args = ap.parse_args(argv)
    try:
        return args.fn(args)
    except FsbError as e:
        raise SystemExit(f"error: {e}")


if __name__ == "__main__":
    sys.exit(main())
