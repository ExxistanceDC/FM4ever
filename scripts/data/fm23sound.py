#!/usr/bin/env python3
"""Forza Motorsport (2023) car sounds -> Forza Motorsport 4 engine sound banks.

    python fm23sound.py banks [--fm2023 DIR]                      the car banks of an FM2023 install
    python fm23sound.py info <bank> [--fm2023 DIR | --fm7 DIR]     samples of one FM2023 / FM7 bank (FSB5)
    python fm23sound.py decode <bank> <out dir> [--fm2023 DIR | --fm7 DIR] [--jobs N]   its samples as WAV
    python fm23sound.py voices <bank> [--fm2023 DIR | --fm7 DIR]   every voice's level on / off throttle (event graph)
    python fm23sound.py build <bank> <media> ... [--fm7 DIR]       FM4 banks, HT files and ET from one bank
    python fm23sound.py fadpcm-check <bank> [...] --fm7 DIR        FM7 banks: setup's C FADPCM against the Python
    python fm23sound.py repack <fm4 bank.fsb> <out.fsb> [--name N] an FM4 XMA bank as PCM16 FSB4 (the codec test)
    python fm23sound.py fsb4 <bank.fsb>                            headers of an FSB4 bank (XMA or PCM)

An FM7 `media` folder's car banks (--fm7: the folder holding it) are read too: one `.bank` per car, a plain
FSB5 of FMOD FADPCM (decoded by setup's C library or the Python twin, the same bytes) and an older event format
(Fev7).  The generator is the same for both sources.

Stdlib only. FMOD's Vorbis is decoded by setup's C library (fm4native: setup\\native\\fm4sound.c with libvorbis
1.3.7, sound_native.py), the only decoder, in the dev build and FM4ever Setup alike; without it there is no FM2023
sound (fm23car.py then keeps the sound donor's).  The generator's inner loops run there too when it is there (the
same bytes as the Python below, which stays the reference: FM4_SOUND_PURE=1 runs it, FM4_SOUND_CHECK=1 both).
ffmpeg (XMA2) is for the dev-time re-pack only.

FM2023 (knowledge base forza\\fm2023-sound-formats.md): media\\pcfamily\\audio\\fmod\\
holds FMOD Studio banks, `<name>.bank` (the events) and `<name>.assets.bank` (one `SND ` chunk: zero padding,
then an FSB5 whose every byte is bit-reversed and XORed with a 16-byte repeating key).  The key is never stored:
key() recovers it from the player's own files (the FSB5 header area is mostly zero bytes, so the most common
reversed byte at each key position is that key byte).

FM4: a PCM16 FSB4 is the form of EngineLFE\\enginelfe.fsb (on the disc): sample mode 0x10, the 80-byte header of the
XMA banks without the XMA block, little-endian samples, every sample's data padded to 32 bytes, headers padded so
the data starts on 32 bytes.  The engine player asks FMOD for a bank's sample by index and never looks at the codec
(fm4-engine-player notes, CCarAudio's emission code); FM4 plays 48 kHz banks.
"""
import argparse
import array
import collections
import glob
import hashlib
import math
import os
import re
import struct
import subprocess
import sys
import wave
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import sound_native                              # noqa: E402

# Forza Motorsport (2023)'s install for a run by hand: the FM4_FM2023 environment variable, else none (--fm2023 needed);
# FM4ever Setup always names the folder it found
DEFAULT_FM2023 = Path(os.environ["FM4_FM2023"]) if os.environ.get("FM4_FM2023") else None
FMOD_DIR = ("media", "pcfamily", "audio", "fmod")
CHECK = bool(os.environ.get("FM4_SOUND_CHECK"))
FFMPEG = ROOT / "Tools" / "ffmpeg" / "bin" / "ffmpeg.exe"

FSB4_VERSION = 0x00040000
FM4_BANK_FLAGS = 0x40
PCM16_MODE = 0x10            # FSOUND_16BITS (enginelfe.fsb)
STEREO_MODE = 0x40           # FSOUND_STEREO
FSB5_RATES = {1: 8000, 2: 11000, 3: 11025, 4: 16000, 5: 22050, 6: 24000, 7: 32000, 8: 44100, 9: 48000, 10: 96000}


class SoundError(ValueError):
    pass


# ----------------------------------------------------------------------------------------------
# FM2023: bank files, the key, FSB5

REV = bytes(int(f"{x:08b}"[::-1], 2) for x in range(256))


def fm2023_root(fm2023):
    """The Forza Motorsport (2023) folder: `fm2023`, else DEFAULT_FM2023. Raises SoundError when neither is there."""
    root = fm2023 or DEFAULT_FM2023
    if not root:
        raise SoundError("no Forza Motorsport (2023) folder: pass --fm2023 <folder> (or set FM4_FM2023)")
    return Path(root)


def fmod_dir(fm2023):
    return fm2023_root(fm2023).joinpath(*FMOD_DIR)


def riff_chunks(d, o=12, end=None):
    """(id, data offset, size) of the RIFF chunks between o and end."""
    end = len(d) if end is None else end
    while o + 8 <= end:
        t = d[o:o + 4]
        s = struct.unpack_from("<I", d, o + 4)[0]
        yield t, o + 8, s
        o += 8 + s + (s & 1)


def snd_chunk(d):
    for t, o, s in riff_chunks(d):
        if t == b"SND ":
            return d[o:o + s]
        if t == b"LIST":
            for t2, o2, s2 in riff_chunks(d, o + 4, o + s):
                if t2 == b"SND ":
                    return d[o2:o2 + s2]
    return None


def _first_nonzero(b):
    m = re.search(rb"[^\x00]", b)
    return m.start() if m else len(b)


def _snd_head(path, want=65536):
    """The start of a bank's SND chunk (snd_chunk's bytes, at least `want` of them past its zero padding, or all of
    it), read by seeking: key() needs only the first 1,500 bytes of each FSB5."""
    with open(path, "rb") as f:
        f.seek(0, 2)
        end = f.tell()

        def walk(o, stop):
            while o + 8 <= stop:
                f.seek(o)
                h = f.read(8)
                if len(h) < 8:
                    return None
                t, s = h[:4], struct.unpack_from("<I", h, 4)[0]
                if t == b"SND ":
                    return o + 8, s
                if t == b"LIST":
                    r = walk(o + 12, o + 8 + s)
                    if r:
                        return r
                o += 8 + s + (s & 1)
            return None

        span = walk(12, end)
        if span is None:
            return None
        f.seek(span[0])
        b = f.read(min(span[1], want))
        if _first_nonzero(b) + 1500 > len(b) and len(b) < span[1]:
            f.seek(span[0])
            b = f.read(span[1])
        return b


_KEY = {}


def key(fm2023=None, banks=40):
    """The 16-byte key, recovered from the player's own FM2023 banks: in the first 1,500 bytes after the
    padding (the FSB5 header and sample headers, mostly zero bytes) the most common bit-reversed byte at each
    position mod 16.  Checked: every bank used must then decrypt to 'FSB5'."""
    d = fmod_dir(fm2023)
    if d in _KEY:
        return _KEY[d]
    files = sorted(d.glob("*.assets.bank"))
    if not files:
        raise SoundError(f"no FMOD banks in {d}")
    step = max(1, len(files) // banks)
    cnt = [collections.Counter() for _ in range(16)]
    used = []
    for p in files[::step]:
        b = _snd_head(p)
        if not b:
            continue
        f = b[_first_nonzero(b):][:1500]
        for j, x in enumerate(f):
            cnt[j % 16][REV[x]] += 1
        used.append(f)
    k = bytes(c.most_common(1)[0][0] for c in cnt)
    for f in used:
        if bytes(REV[f[j]] ^ k[j] for j in range(4)) != b"FSB5":
            raise SoundError("the recovered key does not open every bank (FM2023's encryption changed?)")
    _KEY[d] = k
    return k


def decrypt(data, k):
    tab = [bytes(REV[x] ^ k[j] for x in range(256)) for j in range(16)]
    out = bytearray(len(data))
    for j in range(16):
        out[j::16] = data[j::16].translate(tab[j])
    return bytes(out)


def bank_paths(name, fm2023=None):
    d = fmod_dir(fm2023)
    return d / f"{name}.bank", d / f"{name}.assets.bank"


def read_fsb5(name, fm2023=None):
    """The decrypted FSB5 of FM2023 bank `name` (bytes)."""
    _, assets = bank_paths(name, fm2023)
    b = snd_chunk(assets.read_bytes())
    if b is None:
        raise SoundError(f"{assets.name}: no SND chunk")
    f = decrypt(b[_first_nonzero(b):], key(fm2023))
    if f[:4] != b"FSB5":
        raise SoundError(f"{assets.name}: does not decrypt to FSB5")
    return f


class Fsb5:
    """FSB5 version 1: 60-byte header, per sample a u64 + chunks, a name table, the data."""

    def __init__(self, d):
        magic, ver, n, shs, nms, dsz, mode = struct.unpack_from("<4s6I", d, 0)
        if magic != b"FSB5" or ver not in (0, 1):
            raise SoundError(f"not FSB5 v0/1 ({magic!r} {ver})")
        self.d, self.mode = d, mode
        hs = 60 if ver == 1 else 64
        o = hs
        self.samples = []
        for i in range(n):
            v = struct.unpack_from("<Q", d, o)[0]
            o += 8
            more = v & 1
            s = {"rate": FSB5_RATES.get((v >> 1) & 15), "channels": ((v >> 5) & 1) + 1,
                 "offset": ((v >> 6) & 0x0FFFFFFF) * 16, "length": (v >> 34) & 0x3FFFFFFF, "chunks": {}}
            while more:
                c = struct.unpack_from("<I", d, o)[0]
                o += 4
                more, size, typ = c & 1, (c >> 1) & 0xFFFFFF, (c >> 25) & 0x7F
                s["chunks"][typ] = d[o:o + size]
                o += size
            self.samples.append(s)
        no = hs + shs
        names = struct.unpack_from(f"<{n}I", d, no) if nms else [None] * n
        base = no + nms
        for i, s in enumerate(self.samples):
            if names[i] is not None:
                e = d.index(b"\0", no + names[i])
                s["name"] = d[no + names[i]:e].decode("latin-1")
            else:
                s["name"] = f"sample_{i:03d}"
            end = self.samples[i + 1]["offset"] if i + 1 < n else dsz
            s["size"] = end - s["offset"]
            s["data_at"] = base + s["offset"]
        self.data_base = base


FSB5_VORBIS = 15
_SETUPS = {}


def _pe_sections(d):
    """(image base, [(virtual address, raw size, raw offset)]) of a PE file's bytes, or None."""
    if d[:2] != b"MZ" or len(d) < 0x40:
        return None
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        return None
    nsec, opt_size = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    base = struct.unpack_from("<Q", d, opt + 24)[0] if magic == 0x20B else struct.unpack_from("<I", d, opt + 28)[0]
    out = []
    for k in range(nsec):
        vs, va, rs, raw = struct.unpack_from("<IIII", d, opt + opt_size + 40 * k + 8)
        out.append((va, rs, raw))
    return base, out


def vorbis_setups(crcs, fm2023=None):
    """{crc: FMOD's Vorbis setup header} for the CRC-32s the FSB5 samples name (their chunk 11), from the player's own
    FM2023 install (the game's executable, where FMOD keeps them; each checked by its CRC-32). Raises SoundError."""
    root = fm2023_root(fm2023)
    want = {c for c in crcs if (root, c) not in _SETUPS}
    exes = sorted(root.glob("*.exe"), key=lambda p: -p.stat().st_size) if want else []
    for exe in exes:
        d = exe.read_bytes()
        pe = _pe_sections(d)
        if pe is None:
            continue
        base, secs = pe
        for c in sorted(want):
            tag = struct.pack("<I", c)
            p = d.find(tag, 12)
            while p >= 0 and (root, c) not in _SETUPS:
                ptr, size = struct.unpack_from("<QI", d, p - 12)
                rva = ptr - base
                for va, rs, raw in secs:
                    if 0 < size < 1 << 20 and va <= rva and rva + size <= va + rs:
                        blob = d[raw + rva - va:raw + rva - va + size]
                        if blob[:7] == b"\x05vorbis" and zlib.crc32(blob) == c:
                            _SETUPS[root, c] = blob
                        break
                p = d.find(tag, p + 1)
        want = {c for c in want if (root, c) not in _SETUPS}
        if not want:
            break
    if want:
        raise SoundError(f"FMOD's Vorbis setup header{'s' if len(want) > 1 else ''} "
                         f"{', '.join(f'{c:08x}' for c in sorted(want))} not found in {root}'s executable")
    return {c: _SETUPS[root, c] for c in crcs}


def sample_setup_crc(s):
    """The CRC-32 of the Vorbis setup header an FSB5 sample needs (its VORBISDATA chunk, type 11)."""
    v = s["chunks"].get(11)
    if not v or len(v) < 4:
        raise SoundError(f"{s.get('name')}: no Vorbis data chunk")
    return struct.unpack_from("<I", v)[0]


def decode_sample(fsb, s, setups):
    """One FSB5 sample (of the decrypted FSB5 bytes `fsb`) as array('h'), interleaved, its whole length."""
    try:
        return sound_native.decode(fsb[s["data_at"]:s["data_at"] + s["size"]], setups[sample_setup_crc(s)],
                                   s["channels"], s["rate"], s["length"])
    except RuntimeError as e:
        raise SoundError(f"{s.get('name')}: {e}") from None


# ----------------------------------------------------------------------------------------------
# FM7: an FM7 `media` folder's car banks (knowledge base forza\fm7-car-formats.md "Sound").  The same folder
# layout (media\pcfamily\audio\fmod\<name>.bank), one bank per car: the event data and the `WAVS` waveform table in
# the `.bank` itself, its `SND ` chunk inline (no `.assets.bank`), and after the zero padding a plain FSB5 (no
# encryption), codec 16 = FADPCM, 48 kHz, mono or stereo.  The event data is an older FMOD Studio format (`FMT `
# 0x50 / 0x46): Fev7 below.

FSB5_FADPCM = 16
FADPCM_FRAME = 0x8C             # per channel: 256 samples
# (c1, c2) by coefficient index; every other index (0, 0) - 348 FM7 car banks use indices 0-4 only [V]
FADPCM_COEFS = ((0, 0), (60, 0), (122, 60), (115, 52), (98, 55)) + ((0, 0),) * 11

GAMES = ("fm2023", "fm7")


def read_fsb5_plain(name, root):
    """The FSB5 of an FM7 bank `name` (bytes): its own SND chunk past the zero padding, not encrypted."""
    bank = fmod_dir(root) / f"{name}.bank"
    b = snd_chunk(bank.read_bytes())
    if b is None:
        raise SoundError(f"{bank.name}: no SND chunk")
    f = b[_first_nonzero(b):]
    if f[:4] != b"FSB5":
        raise SoundError(f"{bank.name}: its SND chunk is not a plain FSB5")
    return f


def source_fsb5(name, root=None, game="fm2023"):
    """The FSB5 bytes of bank `name` of either game."""
    return read_fsb5_plain(name, root) if game == "fm7" else read_fsb5(name, root)


def _py_fadpcm(data, channels, frames):
    """FMOD FADPCM -> array('h') of frames x channels, interleaved (setup\\native\\fm4sound.c's twin, the same bytes).
    Per channel, frames of 0x8C bytes for 256 samples, a stereo sample's frames interleaved (left,
    right): u32 LE coefficient indices and u32 LE shifts (a nibble per 32-sample group, the first group
    in the low nibble), i16 hist1 (the sample before the frame) and hist2, then 0x80 data bytes, 4 u32 LE
    words per group, the first sample in each word's low nibble. Per nibble n: s = signed(n) << (shift +
    6) (= sign_extend(n << 28) >> (22 - shift)), s = (s + hist1 * c1 - hist2 * c2) >> 6 (c2 subtracted),
    clamped to 16 bits [V: all 204 samples of an FM7 car bank, the step across a frame start equals the
    step inside one, the RPM loops' spectra sit on the firing harmonics of their named RPM]."""
    blocks = (frames + 255) // 256
    if blocks * channels * FADPCM_FRAME > len(data):
        raise SoundError(f"FADPCM: {len(data)} bytes, {frames} frames x {channels} channels need "
                         f"{blocks * channels * FADPCM_FRAME}")
    out = array.array("h", bytes(2 * frames * channels))
    for c in range(channels):
        for fi in range(blocks):
            o = (fi * channels + c) * FADPCM_FRAME
            ci, sh, h1, h2 = struct.unpack_from("<IIhh", data, o)
            words = struct.unpack_from("<32I", data, o + 12)
            at = fi * 256
            for g in range(8):
                c1, c2 = FADPCM_COEFS[(ci >> 4 * g) & 15]
                shift = ((sh >> 4 * g) & 15) + 6
                for word in words[4 * g:4 * g + 4]:
                    for k in range(8):
                        s = ((((word >> 4 * k) & 15 ^ 8) - 8 << shift) + h1 * c1 - h2 * c2) >> 6
                        if s > 32767:
                            s = 32767
                        elif s < -32768:
                            s = -32768
                        h2, h1 = h1, s
                        if at < frames:
                            out[at * channels + c] = s
                        at += 1
    return out


def decode_fadpcm(fsb, s):
    """One FSB5 FADPCM sample (of the FSB5 bytes `fsb`) as array('h'), interleaved, its whole length: setup's C
    library when it has the decoder, else the Python (the same bytes; FM4_SOUND_CHECK=1 runs both)."""
    data = fsb[s["data_at"]:s["data_at"] + s["size"]]
    y = sound_native.fadpcm(data, s["channels"], s["length"])
    if CHECK:
        return _check("fadpcm", y, _py_fadpcm(data, s["channels"], s["length"]))
    return _py_fadpcm(data, s["channels"], s["length"]) if y is None else y


def read_wav(path):
    """(rate, channels, array('h') interleaved)."""
    with wave.open(str(path), "rb") as w:
        if w.getsampwidth() != 2:
            raise SoundError(f"{path}: not 16-bit")
        a = array.array("h", w.readframes(w.getnframes()))
        return w.getframerate(), w.getnchannels(), a


def write_wav(path, rate, channels, a):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(a.tobytes())


# ----------------------------------------------------------------------------------------------
# FM2023: the FMOD Studio event data (`<bank>.bank`, format 0x8e) - knowledge base forza\fm2023-sound-formats.md
#
# RIFF 'FEV ' > LIST PROJ > one LIST per object kind.  Every object starts with its own 16-byte GUID.  Lists: x16
# count (low bit not part of it: count = v >> 1; bit 15 set = a second u16 follows), then one u16 element size, then
# the elements.  The graph, as decoded from the files:
#   EVTB (event): guid, snapshot guid, timeline, input bus, master track (a GBUS), polyphony...
#   GBUS (a track): GBSB = guid + routable (u16 size, parent bus guid, 2 x u32); BUS = flags, channel layout,
#     pre / post effect lists, mixer strip (u16, volume dB, pitch, VCAs) ...; PRPS = its properties (index 0 =
#     volume dB).  A track's parent is another track of the same event or the event's master track.
#   WAIT (waveform instrument): WAIB = guid + waveform guid (the assets bank's `WAV ` record: guid, u32, u16,
#     u32 FSB5 sample index); INST = the instrument (below); PRPS.  MUIT (multi instrument): MUIB + PLST playlist
#     (play mode, selection mode, entries = instrument guid + weight) + INST.  EVIT (event instrument): EVIB = guid +
#     the nested event's guid + f32 + parameter bindings (u32 id hash, parameter guid, f32 value) + INST.
#   INST: timeline guid, volume dB, pitch (semitones), loop count, flags, 3D offset, trigger chance %, trigger delay
#     (2 f32), quantization (u32 unit, i32 when unit <= 5), auto-pitch parameter guid, auto-pitch reference, seek,
#     polyphony, routable (u16, output bus guid, 2 u32), polyphony behaviour, left trim, seek %, auto-pitch at
#     minimum, then the trigger conditions: i32 byte size + records (u32 type: 0x11 + parameter guid; 0x20 + f32
#     start, f32 end; 0x02 / 0x30 joiners: every condition must hold).
#   PMLO (a parameter sheet): PMLB = guid, parameter guid, instrument guids, flags; CTRO = the controllers whose
#     curves run over that parameter.  CTRL = guid, owner, curve guid, property index; CURV = guid, owner, points
#     (f32 x, f32 y, f32 shape, u32 type).  PROP (in an object's PRPS list): u32 index, u16 method, u16 type
#     (1 = volume), mapping guid, controller guids, modulator guids.  A controller's parameter is the sheet that
#     lists it; its target is the object whose property lists it.
#   Effects on a track: BEFF (built-in: BEFB = guid + u32 type; PMEF = i32 count + parameters (i32 kind: 0/1 f32,
#     2 bool, 3 x16 length + bytes)), PEFF (plugins, e.g. Turn 10's LinearGain / Saturator), SEFF (sends).
#     Types seen: 0x07 gain (dB), 0x0b limiter, 0x12 compressor, 0x14 lowpass (cutoff Hz), 0x1a highpass,
#     0x1b spatializer, 0x24 5-band EQ (per band: type, Hz, Q, gain dB).  Effect parameter automation is property
#     1000 + n; frequencies are automated as ln(Hz).
# Car loops: each sits on EngineRPM over [start, end] (its conditions), auto-pitches on EngineRPM with reference =
# its recorded RPM and 0 at the minimum (rate = rpm / reference), and fades by property 4 (a 0..1 gain curve over
# EngineRPM, shape +-0.255).  Layers (engine, intake, each exhaust set, the hybrid motor) are sub-events; the car's
# engine event plays them as event instruments under conditions on upgrade levels and LOI_Cars_* switches, through
# tracks whose volume is automated on Throttle, NormRPM, Boost, View...

class _R:
    def __init__(self, b, o=0):
        self.b, self.o = b, o

    def u8(self):
        self.o += 1
        return self.b[self.o - 1]

    def u16(self):
        self.o += 2
        return struct.unpack_from("<H", self.b, self.o - 2)[0]

    def i32(self):
        self.o += 4
        return struct.unpack_from("<i", self.b, self.o - 4)[0]

    def u32(self):
        self.o += 4
        return struct.unpack_from("<I", self.b, self.o - 4)[0]

    def f(self):
        self.o += 4
        return struct.unpack_from("<f", self.b, self.o - 4)[0]

    def g(self):
        self.o += 16
        return self.b[self.o - 16:self.o].hex()

    def x16(self):
        v = self.u16()
        if v & 0x8000:
            v = (v & 0x7FFF) | (self.u16() << 15)
        return v

    def lst(self, fn):
        n = self.x16() >> 1
        if n <= 0:
            return []
        self.u16()
        return [fn(self) for _ in range(n)]

    def string(self):
        n = self.x16()
        self.o += n
        return self.b[self.o - n:self.o].rstrip(b"\0").decode("utf-8", "replace")


def _inst(b):
    r = _R(b)
    d = {"timeline": r.g(), "volume": r.f(), "pitch": r.f(), "loop": r.i32(), "flags": r.i32(), "offset3d": r.f(),
         "chance": r.f(), "delay": (r.f(), r.f())}
    unit = r.u32()
    if unit <= 5:
        r.i32()
    d.update(ap_param=r.g(), ap_ref=r.f(), seek=r.f(), poly=r.i32())
    r.u16()
    d["out"] = r.g()
    r.u32(), r.u32()
    d.update(polybeh=r.i32(), ltrim=r.u32(), seekpct=r.f(), ap_min=r.f())
    tot = r.i32()
    end, cond, cur = r.o + max(tot, 0), [], None
    while r.o < end:
        t = r.u32() & 0xFF
        if t == 0x11:
            cur = r.g()
        elif t == 0x20:
            cond.append((cur, r.f(), r.f()))
        elif t == 0x10:
            r.u32()
        elif t not in (0, 1, 2, 3, 0x12, 0x30):
            raise SoundError(f"instrument condition type {t:#x}")
    if r.o != len(b):
        raise SoundError(f"INST: {len(b) - r.o} bytes left")
    d["cond"] = cond
    return d


def _riff_tree(d, o, end):
    out = []
    while o + 8 <= end:
        t = d[o:o + 4]
        s = struct.unpack_from("<I", d, o + 4)[0]
        if t == b"LIST":
            out.append(("L:" + d[o + 8:o + 12].decode("latin-1"), _riff_tree(d, o + 12, o + 8 + s)))
        else:
            out.append((t.decode("latin-1"), d[o + 8:o + 8 + s]))
        o += 8 + s + (s & 1)
    return out


class Fev:
    """The event graph of one FM2023 car bank (`<name>.bank` + the waveform table of `<name>.assets.bank`)."""

    def __init__(self, name, fm2023=None):
        bank, assets = bank_paths(name, fm2023)
        d = bank.read_bytes()
        if d[8:12] != b"FEV ":
            raise SoundError(f"{bank.name}: not an FMOD Studio bank")
        ver = struct.unpack_from("<I", d, 20)[0]
        if ver != 0x8E:
            raise SoundError(f"{bank.name}: bank format {ver:#x}, the decoder knows 0x8e")
        self.name = name
        self.params, self.curves, self.ctrl, self.ctrl_param = {}, {}, {}, {}
        self.events, self.buses, self.instr, self.props, self.effects = {}, {}, {}, collections.defaultdict(list), {}
        self.mods, self.sends, self.plugins = {}, {}, {}
        self._walk(_riff_tree(d, 12, len(d)), None)
        self.wav = {}
        for t, body in self._leaves(_riff_tree(assets.read_bytes(), 12, len(assets.read_bytes()))):
            if t == "WAV " and len(body) >= 26:
                self.wav[body[:16].hex()] = struct.unpack_from("<I", body, 22)[0]
        self.by_name = {}
        for g, p in self.params.items():
            self.by_name.setdefault(p["name"], g)
        self.master_of = {e["master"]: g for g, e in self.events.items()}
        self.uses = collections.defaultdict(list)     # nested event guid -> event instruments
        for g, x in self.instr.items():
            if x["kind"] == "event":
                self.uses[x["event"]].append(g)

    def _leaves(self, tree):
        for t, v in tree:
            if t.startswith("L:"):
                yield from self._leaves(v)
            else:
                yield t, v

    def _walk(self, tree, holder):
        for t, v in tree:
            if t.startswith("L:"):
                kind = t[2:]
                if kind == "PMLO":
                    body = dict(v).get("PMLB")
                    ctro = dict(v).get("CTRO")
                    pg = body[16:32].hex()
                    if ctro:
                        for c in _R(ctro).lst(lambda q: q.g()):
                            self.ctrl_param[c] = pg
                    continue
                if kind == "PRPS":
                    for t2, b in v:
                        if t2 == "PROP":
                            r = _R(b)
                            idx, method, ptype, mapping = r.u32(), r.u16(), r.u16(), r.g()
                            self.props[holder].append({"idx": idx, "type": ptype, "ctrls": r.lst(lambda q: q.g()),
                                                       "mods": r.lst(lambda q: q.g())})
                    continue
                first = v[0] if v and not v[0][0].startswith("L:") else None
                for a, b in v:
                    if not a.startswith("L:"):
                        self._leaf(a, b)
                self._object(kind, dict((a, b) for a, b in v if not a.startswith("L:")))
                self._walk([x for x in v if x[0].startswith("L:")], first[1][:16].hex() if first and len(first[1]) >= 16 else holder)
            else:
                self._leaf(t, v)

    def _leaf(self, t, b):
        r = _R(b)
        if t == "PRMB":
            g, flags, ptype, name = r.g(), r.i32(), r.u32(), r.string()
            mn, mx, df = r.f(), r.f(), r.f()
            self.params[g] = {"name": name, "min": mn, "max": mx, "default": df}
        elif t == "CTRL":
            g, owner, curve, idx = r.g(), r.g(), r.g(), r.i32()
            self.ctrl[g] = {"curve": curve, "idx": idx}
        elif t == "CURV":
            g, owner = r.g(), r.g()
            self.curves[g] = [(x, y, s) for x, y, s, _ in r.lst(lambda q: (q.f(), q.f(), q.f(), q.u32()))]
        elif t == "EVTB":
            g, snap, tl, ibus, master = r.g(), r.g(), r.g(), r.g(), r.g()
            self.events[g] = {"master": master}

    def _object(self, kind, ch):
        if kind in ("GBUS", "RBUS", "MBUS"):
            b = ch[{"GBUS": "GBSB", "RBUS": "RBSB", "MBUS": "MBSB"}[kind]]
            r = _R(ch["BUS "])
            r.u32(), r.u32()
            pre, post = r.lst(lambda q: q.g()), r.lst(lambda q: q.g())
            r.u16()
            self.buses[b[:16].hex()] = {"kind": kind, "parent": b[18:34].hex(), "volume": r.f(), "pitch": r.f(),
                                        "pre": pre, "post": post, "fx": pre + post}
        elif kind == "SEFF":
            b = ch["SEFB"]
            self.sends[b[:16].hex()] = {"to": b[16:32].hex(), "level": struct.unpack_from("<f", b, 32)[0]}
        elif kind == "PEFF":
            b = ch["PEFB"]
            self.plugins[b[:16].hex()] = _R(b, 16).string()
        elif kind in ("WAIT", "MUIT", "EVIT"):
            body = ch.get({"WAIT": "WAIB", "MUIT": "MUIB", "EVIT": "EVIB"}[kind])
            g = body[:16].hex()
            x = {"kind": {"WAIT": "wave", "MUIT": "multi", "EVIT": "event"}[kind], **_inst(ch["INST"])}
            if kind == "WAIT":
                x["waveform"] = body[16:32].hex()
            elif kind == "EVIT":
                x["event"] = body[16:32].hex()
            else:
                r = _R(ch["PLST"])
                r.i32(), r.i32()
                x["entries"] = [e for e, _ in r.lst(lambda q: (q.g(), q.f()))]
            self.instr[g] = x
        elif kind == "BEFF":
            b = ch["BEFB"]
            r = _R(ch["PMEF"])
            vals = []
            n = r.i32()
            if not 0 <= n <= 64:
                raise SoundError(f"effect {b[:16].hex()}: {n} parameters")
            for _ in range(n):
                k = r.i32()
                if k in (0, 1):
                    vals.append(r.f())
                elif k == 2:
                    vals.append(float(r.u8()))
                else:
                    n = r.x16()
                    r.o += n
                    vals.append(None)
            self.effects[b[:16].hex()] = {"type": struct.unpack_from("<I", b, 16)[0], "values": vals}
        elif kind == "MODU":
            b = ch["MODB"]
            r = _R(b)
            r.u16()
            g, owner, idx, mtype = r.g(), r.g(), r.i32(), r.i32()
            self.mods[g] = {"idx": idx, "type": mtype}

    # -- the graph, as voices ------------------------------------------------------------------

    def automations(self, holder, idx):
        """[(parameter name, curve points)] of property idx of object `holder`."""
        out = []
        for p in self.props.get(holder, []):
            if p["idx"] == idx:
                for c in p["ctrls"]:
                    cv = self.ctrl.get(c)
                    pg = self.ctrl_param.get(c)
                    if cv and pg in self.params:
                        out.append((self.params[pg]["name"], self.curves[cv["curve"]]))
        return out

    def auto_value(self, holder, idx, values):
        """The sum of property idx's automation curves of `holder` at `values` (FMOD adds automations on one
        property), or None when there is none."""
        tot = None
        for name, pts in self.automations(holder, idx):
            if name in values and pts:              # an automation whose curve holds no points changes nothing
                tot = (tot or 0.0) + curve_value(pts, values[name])
        return tot

    def instr_gain(self, g, values):
        """Linear gain of an instrument at `values` (0 when its conditions fail): volume dB + its volume
        automation, times its 0..1 fade curves (property 4)."""
        x = self.instr[g]
        for p, a, b in x["cond"]:
            name = self.params.get(p, {}).get("name")
            if name in values and not a <= values[name] <= b:
                return 0.0
        db = self.level_db(g, x["volume"], values)
        gain = _db(db)
        for name, pts in self.automations(g, 4):
            if name in values and pts:
                gain *= max(0.0, curve_value(pts, values[name]))
        return gain

    def level_db(self, holder, base, values):
        """A volume / send level (property 0) in dB: its static value plus its automation (FM2023's format)."""
        return base + (self.auto_value(holder, 0, values) or 0.0)

    def _effect(self, f, values):
        """('gain', linear) / ('filter', (kind, params)) / ('send', (bus, linear)) / None for one effect."""
        if f in self.sends:
            s = self.sends[f]
            lvl = self.level_db(f, s["level"], values)
            return ("send", (s["to"], _db(lvl)))
        fx = self.effects.get(f)
        if fx is None:
            return None            # plugins (Turn 10's LinearGain / Saturator): unity, not modelled
        v = list(fx["values"])
        for i in range(len(v)):
            a = self.auto_value(f, 1000 + i, values)
            if a is not None:
                freq = fx["type"] in (0x14, 0x1A) or (fx["type"] == 0x24 and i % 4 == 1)
                v[i] = math.exp(a) if freq else a
        t = fx["type"]
        if t == 0x07 and v and v[0] is not None:
            return ("gain", _db(v[0]))
        if t == 0x12 and len(v) >= 5:
            # compressor: threshold dB, ratio, attack ms, release ms, makeup dB (FM2023's car return bus)
            return ("filter", ("compressor", tuple(float(x) for x in v[:5])))
        if t == 0x14 and v and v[0]:
            return ("filter", ("lowpass", v[0]))
        if t == 0x1A and v and v[0]:
            return ("filter", ("highpass", v[0]))
        if t == 0x24 and len(v) >= 20:
            bands = [tuple(v[4 * k:4 * k + 4]) for k in range(5)]
            if any(b[0] for b in bands):
                return ("filter", ("eq", bands))
        return None

    def flow(self, bus, values, depth=0):
        """[(linear gain, [filters])] for every path from a track's input to the outside: its effects in order
        (pre-fader, the fader with its volume automation, post-fader), each send into a return bus followed on,
        then the track's parent; an event's master track continues through every event instrument that plays the
        event; a master bus outside any event (or a bus not in the bank) ends the path."""
        x = self.buses.get(bus)
        if x is None or depth > 40:
            return [(1.0, [])]
        g, filt, out = 1.0, [], []

        def run(lst):
            nonlocal g
            for f in lst:
                e = self._effect(f, values)
                if e is None:
                    continue
                if e[0] == "gain":
                    g *= e[1]
                elif e[0] == "filter":
                    filt.append(e[1])
                elif e[0] == "send" and e[1][1] * g > 1e-5:
                    for pg, pf in self.flow(e[1][0], values, depth + 1):
                        out.append((g * e[1][1] * pg, filt + pf))

        run(x["pre"])
        g *= _db(self.level_db(bus, x["volume"], values))
        run(x["post"])
        if g <= 1e-5:
            return out
        if bus in self.master_of:
            users = self.uses.get(self.master_of[bus], [])
            if not users:
                out.append((g, filt))
            for ei in users:
                ig = self.instr_gain(ei, values)
                if ig > 0:
                    for pg, pf in self.flow(self.instr[ei]["out"], values, depth + 1):
                        out.append((g * ig * pg, filt + pf))
        elif x["parent"] in self.buses:
            for pg, pf in self.flow(x["parent"], values, depth + 1):
                out.append((g * pg, filt + pf))
        else:
            out.append((g, filt))
        return out

    def voices(self):
        """The waveform instruments under an event: {sample, instrument, host (its multi instrument or itself),
        auto-pitch parameter, reference, value at the minimum}."""
        owner = {}
        for g, x in self.instr.items():
            if x["kind"] == "multi":
                for e in x["entries"]:
                    owner[e] = g
        out = []
        for g, x in self.instr.items():
            if x["kind"] == "wave" and x["waveform"] in self.wav:
                out.append({"sample": self.wav[x["waveform"]], "instrument": g, "host": owner.get(g, g),
                            "ap_param": self.params.get(x["ap_param"], {}).get("name"), "ap_ref": x["ap_ref"],
                            "ap_min": x["ap_min"],
                            "cond": [(self.params[p]["name"], a, b) for p, a, b in x["cond"] if p in self.params]})
        return out

    def voice_paths(self, v, values):
        """[(linear gain, [filters])] of one voice at `values`."""
        gain = self.instr_gain(v["instrument"], values)
        if v["host"] != v["instrument"]:
            gain *= self.instr_gain(v["host"], values)
        if gain <= 0:
            return []
        return [(gain * pg, pf) for pg, pf in self.flow(self.instr[v["host"]]["out"], values)]

    def voice_gain(self, v, values):
        """(summed linear gain of every path, the filters of the strongest path)."""
        paths = self.voice_paths(v, values)
        if not paths:
            return 0.0, []
        return sum(p[0] for p in paths), max(paths, key=lambda p: p[0])[1]


# FM7: the older FMOD Studio event data (`FMT ` 0x50 / 0x46) - knowledge base forza\fm7-car-formats.md "Sound", next to
# fm2023-sound-formats.md's 0x8e.  Decoded from FM7's own car banks (every record of the 348 car banks
# parses with no byte left over).  The graph is FM2023's (events, tracks, instruments, sheets, controllers, curves,
# properties); the records differ:
#   PRMB: guid, u32 flags, u8 type, string name, f32 min, max, default, 9 bytes, a guid list.  Parameters are local to
#     their event (one "Boost" per event that uses one), so names repeat.
#   INST: FM2023's without its trigger conditions and with a u8 flag where FM2023 has an i32 (bit 0 = a loop) before
#     the 3D offset: timeline guid, volume dB, pitch, loop count, u8, 3D offset, chance %, 2 f32 delay, quantization
#     (u32 unit; i32 when unit <= 5), auto-pitch parameter guid, reference, seek, polyphony, routable (u16, output
#     bus guid, 2 u32), polyphony behaviour, left trim, seek %, auto-pitch at minimum.  123 bytes.
#   PMLO = PMLB (sheet guid = the parameter's own guid, parameter guid, event guid, entries: instrument guid, f32
#     start, f32 length) + CTRO.  An instrument sounds while the parameter is in [start, start + length] (its trigger
#     region; FM2023 keeps these as INST conditions); an instrument listed on several sheets needs all of them.
#   TMLN = TLNB (timeline guid, event guid, ...) + CTRO: controllers over the timeline.  The cars' are one-point curves
#     (a constant, e.g. -10 dB on a track): the pseudo-parameter TIMELINE at 0.
#   CTRL: guid, target object, sheet (a PMLO = its parameter, or a TMLN), curve guid, i32 property index.
#   PROP: as FM2023's, and its mapping guid names a MAP (MPGS/MAP: guid, points f32 x, f32 y) that turns the curve's
#     value into the property's: volume (-42 -> -80 dB, -36 -> -50, -20 -> -20, 0, +10; -42 is the curve's floor:
#     silence), a lowpass cutoff (0 -> 10 Hz, 1 -> 100 ... 10 -> 22 kHz), Turn10LinearGain (0 -> -80 dB, 1 -> +10),
#     parametric EQ gain (0 -> -30 dB, 1 -> 0, 2 -> +30), pitch (-1 -> -24 semitones ... +1 -> +24), fades (identity).
#     A guid with no MAP (FM2023's every PROP) = the value itself.
#   BUS: a u8 where FM2023 has a u32 of flags, then as FM2023's (u32 channel layout, pre / post effect lists, u16,
#     f32 volume dB, f32 pitch ...).  IBUS / IBSB: an event's input bus (a GBSB-like routable).  An event's master
#     track (EVTB's fifth guid) is an MBUS.
#   BEFB: guid, u32 channel layout, u32 FMOD DSP type, u8 (FM2023: guid, u32 type); types 0x0c parametric EQ (centre
#     Hz, bandwidth octaves, gain dB), 0x1b pan / spatializer, 0x1c three-band EQ (low / mid / high gain dB, low and
#     high crossover Hz, slope).  PEFB: guid, u32 layout, plug-in name: "FMOD Lowpass Simple" / "FMOD Highpass Simple"
#     (FM2023's built-in 0x14 / 0x1a, cutoff Hz as their one parameter), Turn10LinearGain (gain driven by the game's
#     mixer parameters: unity, as FM2023's plug-ins), Turn10Saturator.  SEFB: guid, u32 layout, return bus guid, f32
#     level dB, u8.  WAV (the WAVS list of the `.bank` itself): guid, u32, u16, u32 FSB5 sample index, u32.
#   EVTB, EVIB, MUIB / PLST, WAIB, CURV, PMEF: as FM2023's.
# Not modelled (as FM2023's): plug-ins (unity), modulators, the spatializer, transitions / timeline markers; a
# mapping's points are joined linearly [I: the PROP's u16 "method" may name another interpolation].

TIMELINE = "(timeline)"


def _inst7(b):
    r = _R(b)
    d = {"timeline": r.g(), "volume": r.f(), "pitch": r.f(), "loop": r.i32(), "flags": r.u8(), "offset3d": r.f(),
         "chance": r.f(), "delay": (r.f(), r.f())}
    unit = r.u32()
    if unit <= 5:
        r.i32()
    d.update(ap_param=r.g(), ap_ref=r.f(), seek=r.f(), poly=r.i32())
    r.u16()
    d["out"] = r.g()
    r.u32(), r.u32()
    d.update(polybeh=r.i32(), ltrim=r.u32(), seekpct=r.f(), ap_min=r.f())
    if r.o != len(b):
        raise SoundError(f"INST (format 0x50): {len(b) - r.o} bytes left")
    d["cond"] = []
    return d


def _map_value(pts, x):
    """A MAP's points (x, y) joined linearly, clamped at both ends; None: x itself."""
    if not pts:
        return x
    if x <= pts[0][0]:
        return pts[0][1]
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        if x <= x1:
            return y0 if x1 <= x0 else y0 + (y1 - y0) * (x - x0) / (x1 - x0)
    return pts[-1][1]


class Fev7(Fev):
    """The event graph of one FM7 car bank (`<name>.bank`: events and waveform table in the one file; FMOD Studio
    format 0x50).  The same graph as Fev's (voices, paths, gains), from the older records (the notes above)."""

    FORMAT = 0x50
    # the game's distance mix for a car next to the camera (fm23_values): FM7's tracks lowpass the dry signal by
    # DistDryCutoff (0 -> 10 Hz, 1 -> 22 kHz through its mapping; default 0, which would mute every path) and gate
    # the close / far sends by DistDCGain / DistDFGain [I: the parameters' names and ranges; the game sets them]
    PLAYER_VALUES = {"DistDryCutoff": 1.0, "DistENVCutoff": 1.0, "DistDryGain": 0.0, "DistDCGain": 1.0,
                     "DistDFGain": 0.0}
    # group_of's recording-name rules: FM7's kits also name engine loops "..._ENG_Acc_<rpm>" / "..._B_ENG_<rpm>"
    # (71 of 348 FM7 car banks have no other engine loops; FM7 has no LOI_Cars_* switches)
    GROUP_OF_NAME = ((r"EXH|Exh(aust)?_", "exhaust"), (r"INT_|Intake", "intake"), (r"Eng(ine)?|EngB|ENG", "engine"))

    def __init__(self, name, root=None):
        bank = fmod_dir(root) / f"{name}.bank"
        d = bank.read_bytes()
        if d[8:12] != b"FEV ":
            raise SoundError(f"{bank.name}: not an FMOD Studio bank")
        ver = struct.unpack_from("<I", d, 20)[0]
        if ver != self.FORMAT:
            raise SoundError(f"{bank.name}: bank format {ver:#x}, the FM7 decoder knows {self.FORMAT:#x}")
        self.name = name
        self.params, self.curves, self.ctrl, self.ctrl_param = {}, {}, {}, {}
        self.events, self.buses, self.instr, self.props, self.effects = {}, {}, {}, collections.defaultdict(list), {}
        self.mods, self.sends, self.plugins, self.maps, self.sheets = {}, {}, {}, {}, []
        tree = _riff_tree(d, 12, len(d))
        self._walk(tree, None)
        for pg, items in self.sheets:
            for g, start, length in items:
                if g in self.instr:
                    self.instr[g]["cond"].append((pg, start, start + length))
        for plist in self.props.values():
            for p in plist:
                p["map"] = self.maps.get(p.pop("mapping"))
        self.wav = {}
        for t, body in self._leaves(tree):
            if t == "WAV " and len(body) >= 26:
                self.wav[body[:16].hex()] = struct.unpack_from("<I", body, 22)[0]
        self.by_name = {}
        for g, p in self.params.items():
            self.by_name.setdefault(p["name"], g)
        self.master_of = {e["master"]: g for g, e in self.events.items()}
        self.uses = collections.defaultdict(list)
        for g, x in self.instr.items():
            if x["kind"] == "event":
                self.uses[x["event"]].append(g)

    def _walk(self, tree, holder):
        for t, v in tree:
            if not t.startswith("L:"):
                self._leaf(t, v)
                continue
            kind = t[2:]
            ch = {a: b for a, b in v if not a.startswith("L:")}
            if kind in ("PMLO", "TMLN"):
                r = _R(ch["PMLB" if kind == "PMLO" else "TLNB"])
                g = r.g()
                if kind == "PMLO":
                    pg, ev = r.g(), r.g()
                    self.sheets.append((pg, r.lst(lambda q: (q.g(), q.f(), q.f()))))
                else:
                    pg = g
                    self.params.setdefault(g, {"name": TIMELINE, "min": 0.0, "max": 0.0, "default": 0.0})
                if ch.get("CTRO"):
                    for c in _R(ch["CTRO"]).lst(lambda q: q.g()):
                        self.ctrl_param[c] = pg
                continue
            if kind == "PRPS":
                for t2, b in v:
                    if t2 == "PROP":
                        r = _R(b)
                        idx, method, ptype, mapping = r.u32(), r.u16(), r.u16(), r.g()
                        self.props[holder].append({"idx": idx, "type": ptype, "mapping": mapping,
                                                   "ctrls": r.lst(lambda q: q.g()), "mods": r.lst(lambda q: q.g())})
                continue
            first = v[0] if v and not v[0][0].startswith("L:") else None
            for a, b in v:
                if not a.startswith("L:"):
                    self._leaf(a, b)
            self._object(kind, ch)
            self._walk([x for x in v if x[0].startswith("L:")],
                       first[1][:16].hex() if first and len(first[1]) >= 16 else holder)

    def _leaf(self, t, b):
        r = _R(b)
        if t == "PRMB":
            g, flags, ptype, name = r.g(), r.u32(), r.u8(), r.string()
            mn, mx, df = r.f(), r.f(), r.f()
            self.params[g] = {"name": name, "min": mn, "max": mx, "default": df}
        elif t == "CTRL":
            g, target, sheet, curve, idx = r.g(), r.g(), r.g(), r.g(), r.i32()
            self.ctrl[g] = {"curve": curve, "idx": idx}
        elif t == "CURV":
            g, owner = r.g(), r.g()
            self.curves[g] = [(x, y, s) for x, y, s, _ in r.lst(lambda q: (q.f(), q.f(), q.f(), q.u32()))]
        elif t == "EVTB":
            g, snap, tl, ibus, master = r.g(), r.g(), r.g(), r.g(), r.g()
            self.events[g] = {"master": master}
        elif t == "MAP ":
            g = r.g()
            self.maps[g] = r.lst(lambda q: (q.f(), q.f()))

    def _pmef(self, b, g):
        r = _R(b)
        vals = []
        n = r.i32()
        if not 0 <= n <= 64:
            raise SoundError(f"effect {g}: {n} parameters")
        for _ in range(n):
            k = r.i32()
            if k in (0, 1):
                vals.append(r.f())
            elif k == 2:
                vals.append(float(r.u8()))
            else:
                m = r.x16()
                r.o += m
                vals.append(None)
        return vals

    def _object(self, kind, ch):
        if kind in ("GBUS", "RBUS", "MBUS", "IBUS"):
            b = ch[kind[:2] + "SB"]
            r = _R(ch["BUS "])
            r.u8(), r.u32()
            pre, post = r.lst(lambda q: q.g()), r.lst(lambda q: q.g())
            r.u16()
            self.buses[b[:16].hex()] = {"kind": kind, "parent": b[18:34].hex(), "volume": r.f(), "pitch": r.f(),
                                        "pre": pre, "post": post, "fx": pre + post}
        elif kind == "SEFF":
            b = ch["SEFB"]
            self.sends[b[:16].hex()] = {"to": b[20:36].hex(), "level": struct.unpack_from("<f", b, 36)[0]}
        elif kind == "PEFF":
            b = ch["PEFB"]
            r = _R(b, 20)
            name = r.string()
            self.plugins[b[:16].hex()] = name
            typ = {"FMOD Lowpass Simple": 0x14, "FMOD Highpass Simple": 0x1A}.get(name)
            if typ and "PMEF" in ch:
                self.effects[b[:16].hex()] = {"type": typ, "values": self._pmef(ch["PMEF"], b[:16].hex())}
        elif kind in ("WAIT", "MUIT", "EVIT"):
            body = ch.get({"WAIT": "WAIB", "MUIT": "MUIB", "EVIT": "EVIB"}[kind])
            g = body[:16].hex()
            x = {"kind": {"WAIT": "wave", "MUIT": "multi", "EVIT": "event"}[kind], **_inst7(ch["INST"])}
            if kind == "WAIT":
                x["waveform"] = body[16:32].hex()
            elif kind == "EVIT":
                x["event"] = body[16:32].hex()
            else:
                r = _R(ch["PLST"])
                r.i32(), r.i32()
                x["entries"] = [e for e, _ in r.lst(lambda q: (q.g(), q.f()))]
            self.instr[g] = x
        elif kind == "BEFF":
            b = ch["BEFB"]
            self.effects[b[:16].hex()] = {"type": struct.unpack_from("<I", b, 20)[0],
                                          "values": self._pmef(ch["PMEF"], b[:16].hex())}

    # -- values through the PROPs' mappings ------------------------------------------------------

    def _mapped(self, holder, idx):
        """[(parameter name, curve points, mapping points)] of property idx of `holder`."""
        out = []
        for p in self.props.get(holder, []):
            if p["idx"] == idx:
                for c in p["ctrls"]:
                    cv = self.ctrl.get(c)
                    pg = self.ctrl_param.get(c)
                    if cv and pg in self.params and cv["curve"] in self.curves:
                        out.append((self.params[pg]["name"], self.curves[cv["curve"]], p.get("map")))
        return out

    def automations(self, holder, idx):
        return [(n, pts) for n, pts, _ in self._mapped(holder, idx)]

    def auto_value(self, holder, idx, values):
        """The sum of property idx's automation curves of `holder` at `values`, each curve's value through its
        PROP's mapping (a volume curve's floor -42 is -80 dB: silence), or None when there is none."""
        tot = None
        for name, pts, mp in self._mapped(holder, idx):
            if name in values:
                tot = (tot or 0.0) + _map_value(mp, curve_value(pts, values[name]))
        return tot

    def level_db(self, holder, base, values):
        """An automated volume / send level is its automation alone (the static value stands only when nothing
        automates it): the player's car leaves FM7's car banks through sends whose static level is -80 dB and whose
        Focus curve opens them (0 dB at Focus 1), and every automated track's static volume is 0 [I: FMOD Studio's
        UI hides an automated property's own value; checked on FM7 car banks]."""
        a = self.auto_value(holder, 0, values)
        return base if a is None else a

    def instr_gain(self, g, values):
        x = self.instr[g]
        for p, a, b in x["cond"]:
            name = self.params.get(p, {}).get("name")
            if name in values and not a <= values[name] <= b:
                return 0.0
        gain = _db(self.level_db(g, x["volume"], values))
        for name, pts, mp in self._mapped(g, 4):
            if name in values:
                gain *= max(0.0, _map_value(mp, curve_value(pts, values[name])))
        return gain

    def _effect(self, f, values):
        """Fev._effect's, plus FM7's parametric (0x0c) and three-band (0x1c) EQs; automated values come through the
        PROP mappings (cutoffs in Hz: no ln)."""
        if f in self.sends:
            s = self.sends[f]
            return ("send", (s["to"], _db(self.level_db(f, s["level"], values))))
        fx = self.effects.get(f)
        if fx is None:
            return None
        v = list(fx["values"])
        for i in range(len(v)):
            a = self.auto_value(f, 1000 + i, values)
            if a is not None:
                v[i] = a
        t = fx["type"]
        if t == 0x14 and v and v[0]:
            return ("filter", ("lowpass", v[0]))
        if t == 0x1A and v and v[0]:
            return ("filter", ("highpass", v[0]))
        if t == 0x0C and len(v) >= 3 and None not in v[:3] and abs(v[2]) > 0.05:
            return ("filter", ("peq", (float(v[0]), float(v[1]), float(v[2]))))
        if t == 0x1C and len(v) >= 5 and None not in v[:5] and any(abs(x) > 0.05 for x in v[:3]):
            return ("filter", ("eq3", tuple(float(x) for x in v[:5])))
        return None


def open_fev(name, root=None, game="fm2023"):
    """The event graph of bank `name`: an FM2023 install's (Fev) or an FM7 `media` folder's (Fev7)."""
    if game not in GAMES:
        raise SoundError(f"unknown source game {game!r}")
    return Fev7(name, root) if game == "fm7" else Fev(name, root)


def _db(db):
    return 0.0 if db <= -80 else 10 ** (db / 20)



# FMOD Studio curve shape (property automation, fades): the shape s of a point bends the segment that starts there.
# Modelled as y = y0 + (y1 - y0) * t ** (2 ** (4 * s)): s = -0.255 (FM2023's fade-ins) rises fast, +0.255 (its
# fade-outs) falls late, so a neighbouring fade-in / fade-out pair sums to about equal power [I: the law is not
# documented; the pairing and the equal-power result fit the data, the exponent base is inferred].
SHAPE_BASE = 2 ** 4


def curve_value(pts, x):
    if not pts:
        return None
    if x <= pts[0][0]:
        return pts[0][1]
    for (x0, y0, s), (x1, y1, _) in zip(pts, pts[1:]):
        if x <= x1:
            t = 0.0 if x1 <= x0 else (x - x0) / (x1 - x0)
            return y0 + (y1 - y0) * t ** (SHAPE_BASE ** s)
    return pts[-1][1]


def fm23_values(fev, rpm, throttle, idle, redline, **over):
    """FM2023's parameters for the player's car seen from the chase camera, stock parts: every parameter at its
    default, then EngineRPM / RPMRaw / NormRPM ((rpm - idle) / (redline - idle), clamped), Throttle, NegTorque
    (-1 off throttle, 0 on: its range is -1..0), Boost (= throttle, for a charged engine's sheet), MaxSpeed (=
    NormRPM, a stand-in), Focus 1 (the player's car), View 0 (outside: the engine track is 9.5 dB down at views
    0 and 3, the cockpit's 1 and 2), Cockpit 0, Direction / orientation 0 (their defaults are FLT_MAX)."""
    v = {p["name"]: p["default"] for p in fev.params.values()}
    norm = min(1.0, max(0.0, (rpm - idle) / max(1.0, redline - idle)))
    v.update({"EngineRPM": rpm, "RPMRaw": rpm, "NormRPM": norm, "Throttle": throttle, "NegTorque": throttle - 1.0,
              "Boost": throttle, "MaxSpeed": norm, "Focus": 1.0, "View": 0.0, "Cockpit": 0.0, "Direction": 0.0,
              "Event Orientation": 0.0, "Distance": 5.0, "Gear": 3.0, "Speed": 100.0})
    for k, x in v.items():
        if abs(x) > 1e30:
            v[k] = 0.0
    v.update(getattr(fev, "PLAYER_VALUES", {}))         # FM7's distance mix (Fev7); FM2023's Fev has none
    v.update(over)
    return v



# ----------------------------------------------------------------------------------------------
# FM4: FSB4 banks (XMA or PCM16)

def read_fsb4(data):
    """[{name, length, loop, mode, rate, channels, size, data}] of an FSB4 bank of either codec."""
    if data[:4] != b"FSB4":
        raise SoundError("not FSB4")
    n, shs, ds, ver, flags = struct.unpack_from("<IIIII", data, 4)
    o, out = 48, []
    for i in range(n):
        size = struct.unpack_from("<H", data, o)[0]
        name = data[o + 2:o + 32].split(b"\0")[0].decode("latin-1")
        length, comp, ls, le, mode, rate = struct.unpack_from("<IIIIIi", data, o + 32)
        vol, pan, pri, ch = struct.unpack_from("<HhHH", data, o + 56)
        out.append({"name": name, "length": length, "comp": comp, "loop": (ls, le), "mode": mode, "rate": rate,
                    "channels": ch, "header": size, "priority": pri})
        o += size
    p = 48 + shs
    for s in out:
        s["data"] = data[p:p + s["comp"]]
        p += s["comp"]
        if s["mode"] & PCM16_MODE:
            p += (-s["comp"]) % 32
    if p != 48 + shs + ds:
        raise SoundError(f"FSB4 data {p - 48 - shs} bytes, header says {ds}")
    return out


def write_pcm_fsb4(samples):
    """samples: [(name, rate, channels, array('h') interleaved)] -> FSB4 bytes in enginelfe.fsb's form, every
    sample a whole-sample loop (loop 0 .. length - 1, as FM4's engine banks)."""
    hdrs, body = bytearray(), bytearray()
    for name, rate, ch, a in samples:
        if ch not in (1, 2) or len(a) % ch:
            raise SoundError(f"{name}: {ch} channels, {len(a)} values")
        n = len(a) // ch
        pcm = a.tobytes() if sys.byteorder == "little" else _swapped(a)
        nb = name.encode("latin-1")[:29]
        mode = PCM16_MODE | (STEREO_MODE if ch == 2 else 0)
        hdrs += struct.pack("<H30sIIIIIiHhHHffiHh", 80, nb, n, len(pcm), 0, n - 1, mode, rate, 255, 128, 128, ch,
                            1.0, 10000.0, 80, 0, 0)
        body += pcm + bytes((-len(pcm)) % 32)
    pad = (-(48 + len(hdrs))) % 32
    out = b"FSB4" + struct.pack("<IIIII", len(samples), len(hdrs) + pad, len(body), FSB4_VERSION, FM4_BANK_FLAGS)
    out += bytes(8) + hashlib.md5(bytes(hdrs) + bytes(body)).digest() + bytes(hdrs) + bytes(pad) + bytes(body)
    back = read_fsb4(out)
    for (name, rate, ch, a), s in zip(samples, back):
        if s["length"] != len(a) // ch or s["data"] != (a.tobytes() if sys.byteorder == "little" else _swapped(a)):
            raise SoundError(f"{name}: read-back differs")
    return out


def _swapped(a):
    b = array.array("h", a)
    b.byteswap()
    return b.tobytes()


def xma_sample_pcm(s):
    """One XMA2 sample of an FM4 bank (fsb3to4.Sample) decoded with ffmpeg: array('h') interleaved, exactly
    s.length frames (ffmpeg honours the play length; the loops stay seamless, checked on the donor banks)."""
    import tempfile
    data = s.data
    n = len(data) // 2048
    fmt = struct.pack("<HHIIHHH", 0x166, s.channels, s.freq, s.freq * 2 * s.channels // 4, s.channels * 2, 16, 34)
    fmt += struct.pack("<HIIIIIIIBBH", 1, 3 if s.channels == 2 else 1, s.length, 32768, 0, s.length, 0, 0, 0, 4,
                       (n + 15) // 16)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(data)) + data
    with tempfile.TemporaryDirectory(dir=os.environ.get("FM4_SCRATCH")) as t:
        src = Path(t) / "x.wav"
        src.write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)
        r = subprocess.run([str(FFMPEG), "-y", "-loglevel", "error", "-i", str(src), "-f", "s16le", "-acodec",
                            "pcm_s16le", "-"], capture_output=True)
    if r.returncode:
        raise SoundError(f"ffmpeg: {r.stderr.decode(errors='replace')[:200]}")
    a = array.array("h", r.stdout)
    if len(a) != s.length * s.channels:
        raise SoundError(f"{s.name}: decoded {len(a) // s.channels} frames, header says {s.length}")
    return a


# ----------------------------------------------------------------------------------------------
# The generator: one FM2023 car bank -> FM4 engine / intake / exhaust banks, a burble bank, HT files and the ET's
# sound blocks.
#
# FM4 (fm4-engine-player notes, research 4): three loop groups (EmissionGroup 0 intake, 1 engine ambient, 2
# exhaust), at most 16 loops each, one sample set (no on / off-load sets), a loop plays at rate rpm / rpm_sample
# and fades in from rpm_min to the previous loop's rpm_max and out from the next loop's rpm_min to rpm_max with
# gain log2(1 + t).  FM2023 plays more sets than that (the AMG ONE: three exhaust sets, the hybrid motor), each
# loop at rate rpm / reference too.  So each FM4 loop is a premix: at FM4 point R the generator renders FM2023's
# whole group (every loop of every set in the group, at its FM2023 gain and filters for R, full throttle) as a
# seamless loop.  FM4 pitching that loop by rpm / R pitches every part of it as FM2023 does; only the crossfade
# weights between two points are FM4's.  Off throttle FM4 has the group gain and lowpass curves (Throttle input),
# fitted to FM2023's own level and lowpass with the throttle closed.

GROUP_OF_SWITCH = (("LOI_Cars_Exh", "exhaust"), ("LOI_Cars_Intake", "intake"), ("LOI_Cars_Engine", "engine"),
                   ("HybridMotor", "engine"))
GROUP_OF_NAME = ((r"EXH|Exh(aust)?_", "exhaust"), (r"INT_|Intake", "intake"), (r"Eng(ine)?|EngB", "engine"))
FM4_MAX_LOOPS = 16
LOOP_SECONDS = 1.5
XFADE = 4800                    # 0.1 s: the premix's seamless-loop crossfade
RATE = 48000
FM4_GROUP_TAG = {"engine": "EngAmb", "intake": "Int", "exhaust": "Exh"}
FM4_EMISSION = {"intake": 0, "engine": 1, "exhaust": 2}


def event_of(fev, bus):
    seen = 0
    while bus not in fev.master_of and bus in fev.buses and seen < 40:
        bus = fev.buses[bus]["parent"]
        seen += 1
    return fev.master_of.get(bus)


def group_of(fev, v, name):
    """engine / intake / exhaust from the switches of the event instruments that play the loop's event (FM2023's
    LOI_Cars_Engine / Intake / Exh* mix switches, HybridMotor), else from the recording name."""
    ev = event_of(fev, fev.instr[v["host"]]["out"])
    names = set()
    for ei in fev.uses.get(ev, []):
        names |= {fev.params.get(p, {}).get("name", "") for p, a, b in fev.instr[ei]["cond"]}
    for prefix, grp in GROUP_OF_SWITCH:
        if any(n.startswith(prefix) for n in names):
            return grp
    for pat, grp in getattr(fev, "GROUP_OF_NAME", GROUP_OF_NAME):
        if re.search(pat, name):
            return grp
    return None


def pitch_ratio(v, rpm):
    """FMOD auto-pitch: ratio ap_min at the parameter's minimum (0), 1 at the reference, linear."""
    ref = v["ap_ref"] or 1.0
    return v["ap_min"] + (1.0 - v["ap_min"]) * rpm / ref


def _biquad(kind, f0, q=0.7071, gain_db=0.0, fs=RATE):
    w = 2 * math.pi * min(f0, fs * 0.45) / fs
    cw, sw = math.cos(w), math.sin(w)
    al = sw / (2 * q)
    A = 10 ** (gain_db / 40)
    if kind == "lowpass":
        b = ((1 - cw) / 2, 1 - cw, (1 - cw) / 2)
        a = (1 + al, -2 * cw, 1 - al)
    elif kind == "highpass":
        b = ((1 + cw) / 2, -(1 + cw), (1 + cw) / 2)
        a = (1 + al, -2 * cw, 1 - al)
    elif kind == "peak":
        b = (1 + al * A, -2 * cw, 1 - al * A)
        a = (1 + al / A, -2 * cw, 1 - al / A)
    elif kind in ("lowshelf", "highshelf"):
        # RBJ shelves (FM7's three-band EQ, Fev7): s = +1 low, -1 high
        s, r = (1 if kind == "lowshelf" else -1), 2 * math.sqrt(A) * al
        b = (A * ((A + 1) - s * (A - 1) * cw + r), 2 * s * A * ((A - 1) - s * (A + 1) * cw),
             A * ((A + 1) - s * (A - 1) * cw - r))
        a = ((A + 1) + s * (A - 1) * cw + r, -2 * s * ((A - 1) + s * (A + 1) * cw), (A + 1) + s * (A - 1) * cw - r)
    else:
        return None
    return [x / a[0] for x in b] + [a[1] / a[0], a[2] / a[0]]


def _same(a, b):
    """Exactly equal, float bits and all (sequences, tuples of them, numbers)."""
    if isinstance(a, tuple) or isinstance(b, tuple):
        return len(a) == len(b) and all(_same(x, y) for x, y in zip(a, b))
    if isinstance(a, (int, float)) or isinstance(b, (int, float)):
        return struct.pack("<d", float(a)) == struct.pack("<d", float(b))
    if len(a) != len(b):
        return False
    code = "h" if isinstance(a, array.array) and a.typecode == "h" or isinstance(b, array.array) and b.typecode == "h" else "d"
    return array.array(code, a).tobytes() == array.array(code, b).tobytes()


def _check(name, c, py):
    """FM4_SOUND_CHECK: the C's result against the Python's (None from the C: not run)."""
    if c is not None and not _same(c, py):
        raise AssertionError(f"sound_native {name}: the C differs from the Python")
    return py


def _filter(x, c):
    y = sound_native.biquad(x, c)
    return _check("biquad", y, _py_filter(x, c)) if CHECK else (_py_filter(x, c) if y is None else y)


def _py_filter(x, c):
    b0, b1, b2, a1, a2 = c
    y = [0.0] * len(x)
    x1 = x2 = y1 = y2 = 0.0
    for i, xi in enumerate(x):
        yi = b0 * xi + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, xi, y1, yi
        y[i] = yi
    return y


def filters_to_key(filters):
    """A path's filters as a hashable list (cutoffs rounded to 1 Hz)."""
    out = []
    for kind, p in filters:
        if kind == "eq":
            out.append((kind, tuple(tuple(round(x, 3) for x in b) for b in p)))
        elif kind in ("compressor", "peq", "eq3"):
            out.append((kind, tuple(round(x, 3) for x in p)))
        else:
            out.append((kind, round(p)))
    return out


def compressor_of(filters):
    """The compressor parameters on a path, or None."""
    for kind, p in filters:
        if kind == "compressor":
            return p
    return None


def compressor_gain(level_db, params):
    """FMOD compressor as a static curve (the sweeps are steady): above the threshold the level rises 1/ratio
    as fast; the makeup gain is added [I: FMOD's detector (peak / rms) and knee are not modelled]."""
    thr, ratio, att, rel, makeup = params
    over = max(0.0, level_db - thr)
    return _db(makeup - over * (1 - 1 / max(ratio, 1.0)))


def filters_to_biquads(filters):
    """FM2023 path filters -> biquad coefficient lists (5-band EQ: FMOD's band types 1-3 lowpass, 4-6
    highpass, 9 peaking; others left out)."""
    out = []
    for kind, p in filters:
        if kind in ("lowpass", "highpass") and p < 20000:
            out.append(_biquad(kind, p))
        elif kind == "eq":
            for t, f0, q, g in p:
                t = int(t or 0)
                if 1 <= t <= 3 and f0 < 20000:
                    out.append(_biquad("lowpass", f0, q or 0.7071))
                elif 4 <= t <= 6:
                    out.append(_biquad("highpass", f0, q or 0.7071))
                elif t == 9 and abs(g) > 0.05:
                    out.append(_biquad("peak", f0, q or 0.7071, g))
        elif kind == "peq":
            # FM7's parametric EQ: centre Hz, bandwidth in octaves (Q of an analog band that wide), gain dB
            f0, bw, g = p
            if f0 < 20000:
                out.append(_biquad("peak", f0, 1 / (2 * math.sinh(math.log(2) / 2 * max(bw, 0.05))), g))
        elif kind == "eq3":
            # FM7's three-band EQ as the mid gain and two shelves at its crossovers [I: FMOD splits the bands with
            # crossover filters; a shelf pair is the same response away from the crossovers]
            lo, mid, hi, fl, fh = p
            if abs(mid) > 0.05:
                out.append([_db(mid), 0.0, 0.0, 0.0, 0.0])
            if abs(lo - mid) > 0.05:
                out.append(_biquad("lowshelf", fl, 0.7071, lo - mid))
            if abs(hi - mid) > 0.05 and fh < 20000:
                out.append(_biquad("highshelf", fh, 0.7071, hi - mid))
    return [c for c in out if c]


def render_voice(pcm, ratio, n, start=0.0):
    """n output samples of a looping mono sample (floats) played at `ratio`, 4-point Hermite interpolation."""
    y = sound_native.render(pcm, ratio, n, start)
    if CHECK:
        return _check("render", y, _py_render_voice(pcm, ratio, n, start))
    return _py_render_voice(pcm, ratio, n, start) if y is None else y


def _py_render_voice(pcm, ratio, n, start=0.0):
    L = len(pcm)
    out = [0.0] * n
    pos = start % L
    for i in range(n):
        k = int(pos)
        f = pos - k
        xm1, x0, x1, x2 = pcm[k - 1], pcm[k], pcm[(k + 1) % L], pcm[(k + 2) % L]
        c1 = 0.5 * (x1 - xm1)
        c2 = xm1 - 2.5 * x0 + 2 * x1 - 0.5 * x2
        c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1)
        out[i] = ((c3 * f + c2) * f + c1) * f + x0
        pos += ratio
        if pos >= L:
            pos -= L
    return out


def seamless(x, length, xf=XFADE):
    """A rendering of length + xf samples -> a loop of `length` whose end runs into its start: the first xf
    samples are crossfaded (equal power) with the xf samples after the end."""
    if xf not in _XF_WEIGHTS:
        ws = [(i + 0.5) / xf for i in range(xf)]
        _XF_WEIGHTS[xf] = ([math.sin(w * math.pi / 2) for w in ws], [math.cos(w * math.pi / 2) for w in ws])
    y = sound_native.seamless(x, length, *_XF_WEIGHTS[xf])
    if CHECK:
        return _check("seamless", y, _py_seamless(x, length, xf))
    return _py_seamless(x, length, xf) if y is None else y


_XF_WEIGHTS = {}


def _py_seamless(x, length, xf=XFADE):
    out = x[:length]
    for i in range(xf):
        w = (i + 0.5) / xf
        out[i] = x[i] * math.sin(w * math.pi / 2) + x[length + i] * math.cos(w * math.pi / 2)
    return out


def choose_points(refs, lo, hi, most=FM4_MAX_LOOPS, merge=0.025):
    """FM4 loop RPMs: the recorded RPMs of the group's loops inside lo..hi (merged when within 2.5 %), at most
    `most` (the closest pair loses a point first; the ends stay)."""
    pts = []
    for r in sorted(set(round(x) for x in refs)):
        if pts and r < pts[-1] * (1 + merge):
            continue
        pts.append(r)
    pts = [p for p in pts if lo * 0.6 <= p <= hi * 1.25] or pts
    while len(pts) > most:
        gaps = [(pts[i + 1] / pts[i - 1], i) for i in range(1, len(pts) - 1)]
        pts.pop(min(gaps)[1])
    return pts


def _py_pcm(a, ch):
    x = a[::ch]
    dc = sum(x) / max(1, len(x))
    return [(s - dc) / 32768.0 for s in x]


def _sumsq(x, step):
    """sum(s * s for s in x[::step]) (the C: CPython's float sum)."""
    y = sound_native.sumsq(x, step)
    if CHECK or y is None:
        return _check("sumsq", y, sum(s * s for s in x[::step]))
    return y


class Build:
    """One car's FM4 sound from one FM2023 bank (see the section notes).  idle / redline: the car's engine RPM
    range (FM2023's NormRPM; FM4's ET audio_rpm_idle / audio_rpm_redline)."""

    def __init__(self, bank, idle, redline, work, fm2023=None, log=print, game="fm2023"):
        """fm2023: the source's folder (an FM2023 install, or with game "fm7" the folder holding an FM7 `media`
        folder)."""
        self.bank, self.idle, self.redline, self.log, self.game = bank, idle, redline, log, game
        self.fev = open_fev(bank, fm2023, game)
        self.work = Path(work)
        self.work.mkdir(parents=True, exist_ok=True)
        # the FSB5 stays in memory (no copy of the source's data on disk)
        self.fsb = source_fsb5(bank, fm2023, game)
        self.f5 = Fsb5(self.fsb)
        if game == "fm7":
            if self.f5.mode != FSB5_FADPCM:
                raise SoundError(f"{bank}: FSB5 codec {self.f5.mode}, not FMOD FADPCM")
            self.setups = None
        else:
            if self.f5.mode != FSB5_VORBIS:
                raise SoundError(f"{bank}: FSB5 codec {self.f5.mode}, not FMOD Vorbis")
            self.setups = vorbis_setups(sorted({sample_setup_crc(s) for s in self.f5.samples}), fm2023)
        self.names = [s["name"] for s in self.f5.samples]
        self._pcm = {}

    def pcm(self, i):
        """Sample i as floats (-1..1), first channel (FM2023's car loops are mono), decoded once (cache)."""
        if i not in self._pcm:
            s = self.f5.samples[i]
            if s["rate"] != RATE:
                raise SoundError(f"{self.names[i]}: {s['rate']} Hz")
            a = decode_fadpcm(self.fsb, s) if self.setups is None else decode_sample(self.fsb, s, self.setups)
            # without its DC offset (up to 0.02 in FM2023's recordings: inaudible, but a seamless-loop crossfade
            # would make a bump of it once a loop)
            y = sound_native.pcm(a, s["channels"])
            self._pcm[i] = (_check("pcm", y, _py_pcm(a, s["channels"])) if CHECK
                            else _py_pcm(a, s["channels"]) if y is None else y)
        return self._pcm[i]

    def values(self, rpm, throttle):
        return fm23_values(self.fev, rpm, throttle, self.idle, self.redline)

    def ms(self, i):
        """Mean square of sample i."""
        if ("ms", i) not in self._pcm:
            x = self.pcm(i)
            self._pcm["ms", i] = _sumsq(x, 8) / max(1, (len(x) + 7) // 8)
        return self._pcm["ms", i]

    def comp_gain(self, rpm, throttle):
        """The gain FM2023's car compressor applies at rpm / throttle (static, from the rms level of everything
        the car's loops send into it); 1 when no path has one."""
        key = ("comp", round(rpm), throttle)
        if key not in self._pcm:
            vals = self.values(rpm, throttle)
            tot, params = 0.0, None
            for vs in self.loops().values():
                for v in vs:
                    g = sum(pg for pg, pf in self.fev.voice_paths(v, vals) if compressor_of(pf))
                    if g > 0:
                        params = params or next(compressor_of(pf) for pg, pf in self.fev.voice_paths(v, vals)
                                                if compressor_of(pf))
                        tot += g * g * self.ms(v["sample"])
            self._pcm[key] = compressor_gain(10 * math.log10(max(tot, 1e-20)), params) if params else 1.0
        return self._pcm[key]

    def path_gain(self, pg, pf, rpm, throttle):
        return pg * self.comp_gain(rpm, throttle) if compressor_of(pf) else pg

    def loops(self):
        """{group: [voice]} of the RPM loops (auto-pitched on EngineRPM) that FM2023 plays for this car at any
        point of idle..redline on or off throttle."""
        if "loops" in self._pcm:
            return self._pcm["loops"]
        out = collections.defaultdict(list)
        self._pcm["loops"] = out
        for v in self.fev.voices():
            if v["ap_param"] != "EngineRPM" or not v["ap_ref"]:
                continue
            grp = group_of(self.fev, v, self.names[v["sample"]])
            if grp is None:
                continue
            lo, hi = 0.0, 20000.0
            for n, a, b in v["cond"]:
                if n == "EngineRPM":
                    lo, hi = max(lo, a), min(hi, b)
            probe = [x for x in (lo, (lo + hi) / 2, v["ap_ref"], hi) if self.idle * 0.5 <= x <= self.redline * 1.3]
            if any(self.fev.voice_gain(v, self.values(r, t))[0] > 1e-4 for r in probe for t in (1.0, 0.0)):
                v["group"], v["range"] = grp, (lo, hi)
                out[grp].append(v)
        return out

    def premix(self, voices, rpm, throttle=1.0, seconds=LOOP_SECONDS):
        """FM2023's mix of `voices` at a steady rpm / throttle as a seamless loop (floats), and the parts
        [(name, gain)]."""
        n = int(seconds * RATE)
        native = sound_native.loops() is not None and not CHECK
        acc = array.array("d", bytes(8 * (n + XFADE))) if native else [0.0] * (n + XFADE)
        parts = []
        vals = self.values(rpm, throttle)
        for v in voices:
            paths = self.fev.voice_paths(v, vals)
            g = sum(p[0] for p in paths)
            if g < 1e-5:
                continue
            # every path with its own filters (paths with the same filters summed first)
            by_filter = collections.defaultdict(float)
            for pg, pf in paths:
                by_filter[tuple(filters_to_key(pf))] += self.path_gain(pg, pf, rpm, throttle)
            # from a different point of the recording in every premix (FMOD starts FM2023's loops at a random
            # point): two premixes that hold the same recording then sum like two different recordings, not as a
            # copy of it a fixed time apart (a comb filter, heard as phasing between two FM4 loops)
            pcm = self.pcm(v["sample"])
            start = (v["sample"] * 7919 + int(rpm) * 104729) % len(pcm)
            dry = render_voice(pcm, pitch_ratio(v, rpm), n + XFADE, start)
            for key, pg in by_filter.items():
                if pg < 1e-5:
                    continue
                x = dry
                for c in filters_to_biquads(list(key)):
                    x = _filter(x, c)
                if not (native and sound_native.add_scaled(acc, x, pg)):
                    for i, s in enumerate(x):
                        acc[i] += pg * s
            parts.append((self.names[v["sample"]], g))
        return seamless(acc, n), parts

    def level(self, voices, rpm, throttle, which="all"):
        """FM2023's group level (linear rms) at rpm / throttle from the loops' path gains and their own rms:
        which = "all", "filtered" (paths through a lowpass under 18 kHz: FM2023's overrun tracks) or "dry"."""
        tot = 0.0
        vals = self.values(rpm, throttle)
        for v in voices:
            g = 0.0
            for pg, pf in self.fev.voice_paths(v, vals):
                lp = any(k == "lowpass" and p < 18000 for k, p in pf)
                if which == "all" or (which == "filtered") == lp:
                    g += self.path_gain(pg, pf, rpm, throttle)
            if g > 0:
                tot += g * g * self.ms(v["sample"])
        return math.sqrt(tot)

    def on_off_similarity(self, voices, rpm):
        """How alike FM2023's mix at full and closed throttle is in its recordings (cosine of the loops' levels,
        each weighted by its recording's rms): 1 = the same loops in the same balance, only louder or softer."""
        a, b = [], []
        for v in voices:
            w = math.sqrt(self.ms(v["sample"]))
            a.append(w * self.fev.voice_gain(v, self.values(rpm, 1.0))[0])
            b.append(w * self.fev.voice_gain(v, self.values(rpm, 0.0))[0])
        na, nb = math.sqrt(sum(x * x for x in a)), math.sqrt(sum(x * x for x in b))
        return sum(x * y for x, y in zip(a, b)) / (na * nb) if na > 0 and nb > 0 else 1.0

    def half_throttle_mix(self, voices, rpms):
        """(a, b) >= 0 with FM2023's loop levels at half throttle ~ a x (full throttle) + b x (closed), least squares
        over the loops (rms-weighted) at `rpms`."""
        s11 = s22 = s12 = s1y = s2y = 0.0
        for r in rpms:
            for v in voices:
                w = math.sqrt(self.ms(v["sample"]))
                x1 = w * self.fev.voice_gain(v, self.values(r, 1.0))[0]
                x2 = w * self.fev.voice_gain(v, self.values(r, 0.0))[0]
                y = w * self.fev.voice_gain(v, self.values(r, 0.5))[0]
                s11, s22, s12, s1y, s2y = s11 + x1 * x1, s22 + x2 * x2, s12 + x1 * x2, s1y + x1 * y, s2y + x2 * y
        det = s11 * s22 - s12 * s12
        if det <= 1e-30:
            return (0.5, 0.5)
        a, b = (s1y * s22 - s2y * s12) / det, (s2y * s11 - s1y * s12) / det
        if a < 0:
            a, b = 0.0, max(0.0, s2y / s22)
        elif b < 0:
            a, b = max(0.0, s1y / s11), 0.0
        return (a, b)

    def lowpass_off(self, voices, rpm):
        """The lowpass cutoff of the strongest FM2023 path with the throttle closed (Hz, or None)."""
        best = (0.0, None)
        vals = self.values(rpm, 0.0)
        for v in voices:
            for g, filt in self.fev.voice_paths(v, vals):
                cut = min([p for k, p in filt if k == "lowpass"] or [None], key=lambda c: c or 1e9)
                if g > best[0]:
                    best = (g, cut)
        return best[1]


def _curve(px, py, x0, y0, x1, y1, x2, y2, rpm=0.0, thr=0.0, pos=0.0, neg=0.0):
    return (f'<PhysicsCoeff RPM="{rpm:.6f}" Throttle="{thr:.6f}" PosTorque="{pos:.6f}" NegTorque="{neg:.6f}"/>\n'
            f'{py}<ThreePointCurve x0="{x0:.6f}" y0="{y0:.6f}" x1="{x1:.6f}" y1="{y1:.6f}" x2="{x2:.6f}" '
            f'y2="{y2:.6f}"/>')


def _reindent(block, ind):
    """An XML element's lines moved to indent `ind` (its own nesting kept)."""
    lines = [ln.rstrip() for ln in block.strip("\n").splitlines() if ln.strip()]
    first, rest = lines[0].lstrip(), lines[1:]
    # the element's first line comes without its indent (matched from "<"): its children sit one step (2) deeper
    base = min(len(ln) - len(ln.lstrip()) for ln in rest[:-1]) - 2 if len(rest) > 1 else 0
    return [ind + first] + [ind + ln[max(0, base):] for ln in rest]


def dsp_block(ind, gain3, lowpass3=None, exhaust=False, expander=None):
    """The DSP of one FM4 group (HT <DSP> and ET <EmissionGroupN>): a Volume gain curve over Throttle, PEQ off,
    a Lowpass over Throttle when FM2023 closes one off throttle (else off); for the exhaust the sound donor's
    expander (`expander`: its <Expander> element, as every FM4 car's exhaust has one) and both LoadPEQs off
    (FM2023's loops carry the load sound)."""
    i1, i2, i3 = ind + "  ", ind + "    ", ind + "      "
    g0, g1, g2 = gain3
    s = [f"{ind}<Volume>", f"{i1}<Gain>", f"{i2}" + _curve(0, i2, 0.0, g0, 0.5, g1, 1.0, g2, thr=1.0), f"{i1}</Gain>",
         f"{ind}</Volume>",
         f'{ind}<PEQ Active="0">', f"{i1}<Gain>", f"{i2}" + _curve(0, i2, 0.0, 1.0, 0.5, 1.0, 1.0, 1.0), f"{i1}</Gain>",
         f"{i1}<CenterFrequency>", f"{i2}" + _curve(0, i2, 0.0, 1000.0, 0.5, 1000.0, 1.0, 1000.0), f"{i1}</CenterFrequency>",
         f"{i1}<Bandwidth>", f"{i2}" + _curve(0, i2, 0.0, 1.0, 0.5, 1.0, 1.0, 1.0), f"{i1}</Bandwidth>",
         f"{ind}</PEQ>"]
    if exhaust and expander:
        s[5:5] = _reindent(expander, ind)       # after </Volume>, where FM4's own exhaust DSP has it
    if exhaust:
        s += [f"{ind}<LoadPEQ>"]
        for k in ("PosLoad", "NegLoad"):
            s += [f'{i1}<{k} Active="0">', f"{i2}<Gain>", f"{i3}" + _curve(0, i3, 0.0, 1.0, 0.5, 1.0, 1.0, 1.0),
                  f"{i2}</Gain>", f"{i2}<CenterFrequency>", f"{i3}" + _curve(0, i3, 0.0, 300.0, 0.5, 300.0, 1.0, 300.0),
                  f"{i2}</CenterFrequency>", f"{i2}<Bandwidth>", f"{i3}" + _curve(0, i3, 0.0, 1.0, 0.5, 1.0, 1.0, 1.0),
                  f"{i2}</Bandwidth>", f"{i1}</{k}>"]
        s += [f"{ind}</LoadPEQ>"]
    lp = lowpass3 or (22000.0, 22000.0, 22000.0)
    s += [f'{ind}<Lowpass Active="{1 if lowpass3 else 0}">', f"{i1}<CutoffFrequency>",
          f"{i2}" + _curve(0, i2, 0.0, lp[0], 0.5, lp[1], 1.0, lp[2], thr=1.0), f"{i1}</CutoffFrequency>",
          f"{i1}<Resonance>", f"{i2}" + _curve(0, i2, 0.0, 1.0, 0.5, 1.0, 1.0, 1.0), f"{i1}</Resonance>",
          f"{ind}</Lowpass>"]
    return "\n".join(s)


def ht_loops(tag, points, base=0):
    rows = []
    for k, r in enumerate(points):
        lo = 0 if k == 0 else points[k - 1]
        hi = 20000 if k == len(points) - 1 else points[k + 1]
        rows.append(f'    <Loop wavebankindex="{base + k}" rpm_min="{lo}" rpm_sample="{r}" rpm_max="{hi}" volume="1.000000" '
                    f'pitch="1.000000" pitchMin="1.000000" pitchMax="1.000000"/>')
    return "\n".join(rows)


# FM4's loudness from idle to redline: 12 equal stretches of the rev range, dB of the rms of the car's engine sound
# outside the car (engine + intake + exhaust loops x their ET / HT gains x GlobalCarVolume x EngineVolume; no camera
# mix, turbo or gearbox), on throttle and with the throttle closed.  The median of 14 FM4 cars rendered from their own
# disc-1 files with a development tool: the AMG ONE's donor HON_18_NSX_05 (its ET),
# FER_F430_04, HON_S2000_03, CHE_CorvetteZ06_06, BMW_M3E92_08, LAM_Gallardo_05, MAZ_RX8Mazdaspeed_04, NIS_GTRSpecV_10,
# SUB_WRXSTi_08, MER_SLSAMG_11, TOY_SupraRZ_98, FOR_FocusRS_09, ACU_NSX_05, DOD_ViperSRT10_03.
# "on" runs idle -> redline, "off" redline -> idle (as the sweeps do).
FM4_LOUDNESS = {"on": [-22.6, -20.1, -17.3, -16.0, -16.1, -14.5, -14.9, -13.8, -12.7, -13.4, -13.1, -13.1],
                "off": [-19.2, -18.6, -18.9, -19.6, -19.7, -20.1, -20.2, -21.2, -22.6, -24.5, -25.7, -28.4]}
CEILING = 0.891                 # -1 dBFS: the loops' peak after the limiter
OVERRUN_SIMILARITY = 0.9        # on / off-throttle mixes less alike than this get the overrun slot
XFADE_DIP_DB = 1.0
LIMIT_LOOKAHEAD = 96            # 2 ms
LIMIT_RELEASE = 2400            # 50 ms


def _rms(x):
    return math.sqrt(_sumsq(x, 4) / max(1, (len(x) + 3) // 4))


def limit_loop(x, ceiling=CEILING):
    """A peak limiter over a seamless loop (the loop runs into itself, so the gain is worked out circularly): the
    gain at each sample is the smallest the next 2 ms need to stay under the ceiling, recovering over 50 ms.
    Returns (limited loop, largest gain reduction dB, share of samples reduced by more than 0.5 dB)."""
    return _limit_scaled(x, None, ceiling)


def _limit_scaled(x, scale, ceiling=CEILING):
    """limit_loop([v * scale for v in x]) (scale None: x itself)."""
    r = sound_native.limit(x, 1.0 if scale is None else scale, ceiling, LIMIT_LOOKAHEAD, LIMIT_RELEASE) \
        if len(x) else None
    if r is not None:
        y, worst, under, limited = r
        r = (y, -20 * math.log10(worst), under / len(x)) if limited else (y, 0.0, 0.0)
    if CHECK or r is None:
        return _check("limit", r, _py_limit_loop(x if scale is None else [v * scale for v in x], ceiling))
    return r


def _py_limit_loop(x, ceiling=CEILING):
    n = len(x)
    raw = [min(1.0, ceiling / abs(s)) if s else 1.0 for s in x]
    if min(raw) >= 1.0:
        return list(x), 0.0, 0.0
    ext = raw + raw + raw[:LIMIT_LOOKAHEAD]
    # the minimum over the next LIMIT_LOOKAHEAD samples (a monotonic queue)
    look = [1.0] * (2 * n)
    q = collections.deque()
    for i in range(len(ext) - 1, -1, -1):
        while q and ext[q[-1]] >= ext[i]:
            q.pop()
        q.append(i)
        while q[0] > i + LIMIT_LOOKAHEAD:
            q.popleft()
        if i < 2 * n:
            look[i] = ext[q[0]]
    a = 1.0 / LIMIT_RELEASE
    g, out = 1.0, [0.0] * (2 * n)
    for i in range(2 * n):
        g = min(look[i], g + (1.0 - g) * a)
        out[i] = g
    gain = out[n:]                  # the second pass: the circular steady state
    y = [s * k for s, k in zip(x, gain)]
    worst = min(gain)
    return y, -20 * math.log10(worst), sum(1 for k in gain if k < 0.944) / n


def level_loop(x, target_rms):
    """The loop scaled to `target_rms`, its peaks held under the ceiling by limit_loop (a few rounds, since the
    limiter takes some level away).  Returns (loop, achieved rms, gain reduction dB, share limited)."""
    cur = _rms(x) or 1e-9
    s = target_rms / cur
    gr = share = 0.0
    y = x
    for _ in range(5):
        y, gr, share = _limit_scaled(x, s)
        got = _rms(y) or 1e-9
        if got >= target_rms * 0.97 or gr > 24:
            break
        s *= target_rms / got
    return y, _rms(y), gr, share


def _interp(xs, ys, x):
    if x <= xs[0]:
        return ys[0]
    for (x0, y0), (x1, y1) in zip(zip(xs, ys), zip(xs[1:], ys[1:])):
        if x <= x1:
            return y0 + (y1 - y0) * (x - x0) / (x1 - x0)
    return ys[-1]


def level_slots(model, loops, loudness, idle, redline, log=print):
    """Bring the car to FM4's loudness (`loudness`: {"on": [dB x 12], "off": [dB x 12]}, the median FM4 car's level
    over 12 equal stretches of its rev range, measured with a development tool): per FM4 point R the gain that makes FM4's
    sum of the slots (their loop rms x their Throttle gain) equal the target at R on throttle (engine / exhaust
    slots) and with the throttle closed (the overrun slot, given what the others still play then); every loop then
    reaches its level through the limiter.  FM2023's balance between the slots at R, and its sound inside each
    loop, stay; its loudness over the revs and its peaks are FM4's.  Returns (loops, per-slot gains dB, limiter)."""
    parts = len(loudness["on"])
    centres = [idle + (redline - idle) * (k + 0.5) / parts for k in range(parts)]
    # the "off" list runs as its sweep does, redline down to idle; +1 dB for FM4's crossfade dip between two points
    # (log2 gains summing two different loops: up to 1.7 dB down midway; measured 1.1 dB on the AMG ONE's sweep)
    curves = {"on": loudness["on"], "off": list(reversed(loudness["off"]))}
    target = {kind: (lambda r, kind=kind: _db(_interp(centres, curves[kind], r) + XFADE_DIP_DB)) for kind in ("on", "off")}
    slots = model["slots"]
    rms = {s: [_rms(m) for m in loops[s]] for s in loops}
    gl = {s: [_db(d) for d in slots[s]["gain_db"]] for s in slots}

    def slot_rms(s, r):
        return _db(_interp(slots[s]["points"], [20 * math.log10(max(x, 1e-9)) for x in rms[s]], r))

    overrun = model["overrun_slot"]
    on_slots = [s for s in slots if not (overrun and s == "intake")]

    def g_on(r):
        tot = math.sqrt(sum((slot_rms(s, r) * gl[s][2]) ** 2 for s in on_slots)) or 1e-9
        return target["on"](r) / tot

    def g_off(r):
        rest = math.sqrt(sum((slot_rms(s, r) * g_on(r) * gl[s][0]) ** 2 for s in on_slots))
        want = math.sqrt(max(target["off"](r) ** 2 - rest ** 2, (0.25 * target["off"](r)) ** 2))
        return want / ((slot_rms("intake", r) * gl["intake"][0]) or 1e-9)

    out, gains, stats = {}, {}, {}
    for s, mixes in loops.items():
        out[s], gains[s], stats[s] = [], [], []
        for r, m, cur in zip(slots[s]["points"], mixes, rms[s]):
            g = g_off(r) if (overrun and s == "intake") else g_on(r)
            y, got, gr, share = level_loop(m, cur * g)
            out[s].append(y)
            gains[s].append(round(20 * math.log10(max(g, 1e-9)), 1))
            stats[s].append((round(gr, 1), round(100 * share, 1)))
        log(f"  loudness {s}: gain dB {gains[s]}; limiter dB / % of samples {stats[s]}")
    if not overrun:
        # one sample set: the closed-throttle level only through the slots' Throttle curves
        offs = []
        for r in centres:
            lv = math.sqrt(sum((slot_rms(s, r) * g_on(r) * gl[s][0]) ** 2 for s in on_slots)) or 1e-9
            offs.append(20 * math.log10(target["off"](r) / lv))
        f = sum(offs) / len(offs)
        for s in slots:
            g0, g5, g1 = slots[s]["gain_db"]
            slots[s]["gain_db"] = (min(0.0, g0 + f), g5, g1)
    mid = (idle + redline) / 2
    return out, gains, stats, (g_off(mid) if overrun else g_on(mid))


def _to16(xs, norm):
    y = sound_native.to16(xs, norm, False)
    return _check("to16", y, _py_to16(xs, norm)) if CHECK or y is None else y


def _py_to16(xs, norm):
    return array.array("h", (max(-32767, min(32767, int(round(s * norm * 32767)))) for s in xs))


def _to16_trunc(xs):
    y = sound_native.to16(xs, 1.0, True)
    return _check("to16t", y, _py_to16_trunc(xs)) if CHECK or y is None else y


def _py_to16_trunc(xs):
    return array.array("h", (max(-32767, min(32767, int(s * 32767))) for s in xs))


BURBLE_FILL = 5         # a missing burble / backfire kind: this many of the other kind (FM4: backfires 3-5)


def check_burble_counts(burbles, backfires, samples=None):
    """FM4's burble rule: both counts 1..15 (its parser clamps to 0..15; a 0 crashes the game, rand % 0), and the bank
    holds burbles + backfires samples."""
    if not (1 <= burbles <= 15 and 1 <= backfires <= 15):
        raise SoundError(f"burbles={burbles} backfires={backfires}: FM4 needs 1..15 of each (0 crashes the game)")
    if samples is not None and burbles + backfires != samples:
        raise SoundError(f"burbles {burbles} + backfires {backfires} != the bank's {samples} samples")


def _rel_db(xs, ref):
    """The mean of 20 log10(x / ref) over the points (silence counts as -80 dB)."""
    return sum(max(-80.0, 20 * math.log10(max(x, 1e-9) / max(r, 1e-9))) for x, r in zip(xs, ref)) / len(ref)


def build_car(bank, media, idle, redline, et_template, donor_exh_ht, out, work, fm2023=None, gain=1.0,
              burble_volume=0.5, log=print, car_volume=1.0, loudness=FM4_LOUDNESS, overrun_mix="all",
              volume_adjustments=None, game="fm2023"):
    """Writes out\\banks (FSB4 PCM16 48 kHz; burbles\\), out\\ht, out\\et\\<media>_ET.xml, out\\model.json.

    FM4's three slots: EngineAmbient = FM2023's engine layers (and the hybrid motor), ExhaustL = its exhaust
    sets at full throttle, EngineIntake = its intake.  When FM2023 sends the exhaust through a lowpassed overrun
    track with the throttle closed (the AMG ONE: a 700 Hz lowpass, the other exhaust sets muted), the intake slot
    carries that overrun mix instead (FM2023's intake, ~40 dB under the exhaust outside the car, joins the engine
    premix) and the two exhaust slots crossfade over Throttle: FM4 has one sample set per slot, so a second set
    needs a second slot."""
    import json
    b = Build(bank, idle, redline, work, fm2023, log, game)
    tag = f"F23_{media}"
    lay = b.loops()
    for grp in ("engine", "exhaust"):
        if not lay.get(grp):
            raise SoundError(f"{bank}: no {grp} loops")
    probe = [idle + (redline - idle) * k / 4 for k in range(1, 5)]
    # an overrun set: FM2023 closes the throttle onto a lowpassed track (the AMG ONE, the A110), or onto other
    # recordings (exhaust "Dec" sets: the Emira's off-throttle character was 22 % with its on-throttle loops turned down)
    lowpassed = any((b.lowpass_off(lay["exhaust"], r) or 99999) < 18000 for r in probe)
    allv = [v for vs in lay.values() for v in vs]
    overrun = lowpassed or min(b.on_off_similarity(allv, r) for r in probe) < OVERRUN_SIMILARITY
    half = None
    if overrun and not lowpassed:
        # FM2023's half throttle as a mix of its full- and closed-throttle loops (least squares over the loops'
        # levels at the probe rpms): the on slots' and the overrun slot's gains at Throttle 0.5
        half = b.half_throttle_mix(allv, probe)
    if overrun:
        # overrun = "all": the intake slot holds FM2023's whole closed-throttle mix (engine + intake + exhaust) and the
        # engine slot is silent with the throttle closed (FM2023's engine and intake off throttle are not its on-throttle
        # loops turned down: the A110's off-throttle character 42 % that way); "exhaust": the exhaust's
        # overrun only, the engine slot turned down by FM2023's level (the AMG ONE's approved sound)
        ov = lay["exhaust"] + (lay["engine"] + lay.get("intake", []) if overrun_mix == "all" else [])
        slots = {"engine": (lay["engine"] + lay.get("intake", []), 1.0, "EngineAmbient"),
                 "intake": (ov, 0.0, "EngineIntake"),
                 "exhaust": (lay["exhaust"], 1.0, "ExhaustL")}
    else:
        slots = {"engine": (lay["engine"], 1.0, "EngineAmbient"),
                 "intake": (lay.get("intake") or lay["engine"], 1.0, "EngineIntake"),
                 "exhaust": (lay["exhaust"], 1.0, "ExhaustL")}
    model = {"bank": bank, "media": media, "idle": idle, "redline": redline, "tag": tag, "overrun_slot": overrun,
             "slots": {}}
    loops = {}
    for slot, (vs, thr, xml) in slots.items():
        pts = choose_points([v["ap_ref"] for v in vs], idle, redline)
        mixes = []
        for r in pts:
            x, parts = b.premix(vs, r, thr)
            mixes.append(x)
            log(f"  {slot} (throttle {thr:g}) {r:6} rpm: " + ", ".join(f"{n} {20 * math.log10(g):+.1f} dB" for n, g in parts))
        loops[slot] = mixes
        # FM4's gain curve over Throttle (0, 0.5, 1) for this slot, from FM2023's levels at the points
        lv = {(w, t): [b.level(vs, r, t, w) for r in pts] for w in ("all", "dry", "filtered") for t in (0.0, 0.5, 1.0)}
        if half and slot in ("engine", "exhaust"):
            g = (-80.0 if overrun_mix == "all" or slot == "exhaust" else _rel_db(lv["all", 0.0], lv["all", 1.0]),
                 max(-80.0, 20 * math.log10(max(half[0], 1e-4))), 0.0)
        elif half and slot == "intake":
            g = (0.0, max(-80.0, 20 * math.log10(max(half[1], 1e-4))), -80.0)
        elif overrun and slot == "exhaust":
            g = (-80.0, _rel_db(lv["dry", 0.5], lv["dry", 1.0]), 0.0)
        elif overrun and overrun_mix == "all" and slot == "engine":
            g = (-80.0, _rel_db(lv["all", 0.5], lv["all", 1.0]), 0.0)
        elif overrun and slot == "intake":
            g = (0.0, _rel_db(lv["filtered", 0.5], lv["all", 0.0]), _rel_db(lv["filtered", 1.0], lv["all", 0.0]))
        else:
            g = (_rel_db(lv["all", 0.0], lv["all", 1.0]), _rel_db(lv["all", 0.5], lv["all", 1.0]), 0.0)
        model["slots"][slot] = {"fm4_group": xml, "throttle": thr, "points": pts, "gain_db": g,
                                "voices": sorted({b.names[v["sample"]] for v in vs}),
                                "level_db": [20 * math.log10(max(x, 1e-9)) for x in lv["all", thr]]}
    if loudness:
        # FM4's loudness: every loop at the level that makes
        # the car play as loud as FM4's own cars over the revs, its peaks limited; the loops are then final
        loops, lg, ls, burble_scale = level_slots(model, loops, loudness, idle, redline, log)
        model["loudness"] = {"target": loudness, "gain_db": lg, "limiter_db_share": ls}
        norm = 1.0
        model["norm_db"] = 0.0
    else:
        peak = max(max(abs(s) for s in m) for ms in loops.values() for m in ms)
        norm = CEILING / peak
        burble_scale = norm
        model["norm_db"] = 20 * math.log10(norm)
    banks = Path(out) / "banks"
    banks.mkdir(parents=True, exist_ok=True)
    to16 = lambda xs: _to16(xs, norm)
    for slot, ms in loops.items():
        smp = []
        for r, m in zip(model["slots"][slot]["points"], ms):
            mono = to16(m)
            if slot == "exhaust":
                # stereo: the right channel is the same loop half a loop later (decorrelated, still seamless)
                h = len(mono) // 2
                st = array.array("h", [0]) * (2 * len(mono))
                st[0::2], st[1::2] = mono, mono[h:] + mono[:h]
                smp.append((f"{FM4_GROUP_TAG[slot]}_{r:05d}", RATE, 2, st))
            else:
                smp.append((f"{FM4_GROUP_TAG[slot]}_{r:05d}", RATE, 1, mono))
        (banks / f"{tag}_{FM4_GROUP_TAG[slot]}.fsb").write_bytes(write_pcm_fsb4(smp))
    # burbles: FM2023's overrun / burble one-shots (the loudest first, at most 15), then its backfires
    vals_off = b.values((idle + redline) / 2, 0.0)
    shots = []
    for v in b.fev.voices():
        nm = b.names[v["sample"]]
        if v["ap_param"] or not re.search(r"Burb|OVERRUN|Pop|Backfire|Bang", nm, re.I):
            continue
        shots.append((b.fev.voice_gain(v, vals_off)[0], nm, v))
    burb = sorted([s for s in shots if not re.search(r"Backfire|Bang", s[1], re.I) and s[0] > 0], key=lambda s: -s[0])[:15]
    bang = sorted([s for s in shots if re.search(r"Backfire|Bang", s[1], re.I)], key=lambda s: -s[0])[:15]
    # never a zero count: FM4 picks a burble as rand % burbles and a backfire as rand % backfires, and with 0 the
    # recompiled divide gives 0, so the index is the whole random number and reads past the car's 15 emission slots
    # (sub_822D6A28 822D6B94 / 822D6C58, sub_822C8708; the NSX crashed at a race start with burbles="0").
    # FM4's own HTs use 2 or 9 burbles and 3-5 backfires: a missing kind takes the other kind's loudest (at most 5)
    if burb and not bang:
        bang = burb[:BURBLE_FILL]
    elif bang and not burb:
        burb = bang[:BURBLE_FILL]
    exh_ref = b.level(lay["exhaust"], (idle + redline) / 2, 0.0) or 1.0
    pops = []
    for g, nm, v in burb + bang:
        # at FM2023's level next to the overrun (a backfire FM2023 leaves off here: 10 dB under the exhaust), scaled
        # as the overrun was; limited like the loops
        rel = (g if g > 0 else 0.3 * exh_ref) * burble_scale
        pcm, _, _ = _limit_scaled(b.pcm(v["sample"]), rel)
        pops.append((nm[-29:], RATE, 1, _to16_trunc(pcm)))
    if pops:
        check_burble_counts(len(burb), len(bang), len(pops))
        (banks / "burbles").mkdir(exist_ok=True)
        (banks / "burbles" / f"{tag}_Pops.fsb").write_bytes(write_pcm_fsb4(pops))
    model["burbles"] = [nm for _, nm, _ in burb]
    model["backfires"] = [nm for _, nm, _ in bang]
    # HT files and the ET
    htd = Path(out) / "ht"
    htd.mkdir(exist_ok=True)
    donor = Path(donor_exh_ht).read_text(encoding="latin-1").replace("\r\n", "\n") if donor_exh_ht else ""
    blocks = {}
    for slot, m in model["slots"].items():
        blocks[slot] = tuple(min(1.0, gain * _db(d)) for d in m["gain_db"])
        m["fm4_gain"] = blocks[slot]
    for slot in ("engine", "intake"):
        m = model["slots"][slot]
        xml = m["fm4_group"]
        (htd / f"{tag}_{FM4_GROUP_TAG[slot]}_HT.xml").write_text(
            f'<Soundbank name="{tag}_{FM4_GROUP_TAG[slot]}.fsb">\n  <{xml}>\n{ht_loops(tag, m["points"])}\n  </{xml}>\n'
            f"  <DSP>\n{dsp_block('    ', blocks[slot])}\n  </DSP>\n</Soundbank>\n", encoding="latin-1", newline="\r\n")
    pts = model["slots"]["exhaust"]["points"]
    keep = ""
    for k in ("EngineSettings", "ExhaustNoise"):
        m = re.search(rf"  <{k} [^>]*/>\n", donor)
        keep += m.group(0) if m else ""
    # the donor's Burble block with the new bank; a car with no FM2023 pops keeps the donor's own block (its bank and
    # counts), never an exhaust HT without one
    m = re.search(r"  <Burble>.*?</Burble>\n", donor, re.S)
    burble = m.group(0) if m else ""
    if m and pops:
        burble = re.sub(r"<Wavebank [^>]*/>", f'<Wavebank name="{tag}_Pops.fsb" burbles="{len(burb)}" backfires="{len(bang)}"/>',
                        m.group(0))
    for nb, nk in re.findall(r'<Wavebank [^>]*burbles="(\d+)" backfires="(\d+)"', burble):
        check_burble_counts(int(nb), int(nk))
    raw = Path(et_template).read_text(encoding="latin-1")
    et = raw.replace("\r\n", "\n")
    # the exhaust's expander as the sound donor has it (its HT's, which wins over its ET's): FM4's chain after the
    # group gain, kept as every FM4 car has it (the loudness target was measured before it, research 9.7)
    m = (re.search(r"<DSP>.*?(<Expander>.*?</Expander>)", donor, re.S)
         or re.search(r"<EmissionGroup2>.*?(<Expander>.*?</Expander>)", et, re.S))
    expander = m.group(1) if m else None
    (htd / f"{tag}_Exh_HT.xml").write_text(
        f'<Soundbank name="{tag}_Exh.fsb">\n  <ExhaustL>\n{ht_loops(tag, pts)}\n  </ExhaustL>\n  <ExhaustR>\n'
        f"{ht_loops(tag, pts, len(pts))}\n  </ExhaustR>\n{keep}{burble}  <DSP>\n"
        f"{dsp_block('    ', blocks['exhaust'], None, True, expander)}\n"
        f"  </DSP>\n</Soundbank>\n", encoding="latin-1", newline="\r\n")
    for blk, slot in (("EngineAmbient", "engine"), ("EngineIntake", "intake"), ("Exhaust", "exhaust")):
        name = f"{tag}_{FM4_GROUP_TAG[slot]}_HT.xml"
        et = re.sub(rf"(<{blk}>\s*<Upgrade )[^/]*/>", lambda mm: mm.group(1) + " ".join(
            f'{lv}="{name}"' for lv in re.findall(r'(L\d)="', mm.group(0))) + "/>", et)
    for slot, n in FM4_EMISSION.items():
        et = re.sub(rf"(<EmissionGroup{n}>\n).*?(\n\s*</EmissionGroup{n}>)",
                    lambda mm: mm.group(1) + dsp_block("      ", blocks[slot], None, slot == "exhaust", expander)
                    + mm.group(2), et, flags=re.S)
    # FM4's last stage stays as the sound donor has it: for the player's car the game runs the car through its
    # Distortion / TrashDSP (498 / 499 of FM4's 501 ETs have them on) and then sets the car's master volume to that
    # stage's VolumeCompensate; with both off it sets 1.0 and the stage's gain is missing (game code 82336EC0 ..
    # 8233748C, research 9.7: the AMG ONE played low in game with them off).  FM4_LOUDNESS is the
    # level before that stage, so a car levelled to it and kept on its donor's stage plays where its donor plays.
    # FocusPEQ (a coloured EQ the target includes) stays off.
    et = re.sub(r'<FocusPEQ Active="1"', '<FocusPEQ Active="0"', et)
    # the whole car's level: FM2023's loudness over the revs is in the loops (about 18 dB from idle to redline for
    # the AMG ONE, FM4's own cars ~7 dB), so the car curve is flat, at FM4's highest values (GlobalCarVolume 1.0
    # and EngineVolume 1.0 are FM4's own maxima over its 501 ETs): the loudest the loops can be next to FM4's cars
    et = re.sub(r"(<GlobalCarVolume>.*?<ThreePointCurve )([^/]*)/>", lambda mm: mm.group(1) + re.sub(
        r'y(\d)="[^"]*"', lambda m2: f'y{m2.group(1)}="{car_volume:.6f}"', mm.group(2)) + "/>", et, flags=re.S)
    et = re.sub(r'EngineVolume="[^"]*"', 'EngineVolume="1.000000"', et)
    et = re.sub(r'BurbleVolume="[^"]*"', f'BurbleVolume="{burble_volume:.6f}"', et)
    # a car's own VolumeAdjustments (registry fm2023_sound "volume_adjustments", opt-in): e.g. SuperChargerVolume 0
    # where FM2023 plays no supercharger sound for the car (the Emira)
    for k, v in (volume_adjustments or {}).items():
        et, n = re.subn(rf'(<VolumeAdjustments\b[^>]*\b{k}=")[^"]*(")', rf"\g<1>{float(v):.6f}\g<2>", et)
        if n != 1:
            raise SoundError(f"the ET has no VolumeAdjustments {k}")
    et = re.sub(r'audio_rpm_idle="[^"]*"', f'audio_rpm_idle="{int(idle)}"', et)
    et = re.sub(r'audio_rpm_redline="[^"]*"', f'audio_rpm_redline="{int(redline)}"', et)
    (Path(out) / "et").mkdir(exist_ok=True)
    (Path(out) / "et" / f"{media}_ET.xml").write_text(et.replace("\n", "\r\n") if "\r\n" in raw else et,
                                                      encoding="latin-1", newline="")
    (Path(out) / "model.json").write_text(json.dumps(model, indent=1) + "\n", encoding="utf-8")
    return model


# ----------------------------------------------------------------------------------------------
# Commands

def _source(args):
    """(folder, game) of a command's source: --fm7 (the folder holding an FM7 `media` folder) or --fm2023."""
    return (args.fm7, "fm7") if getattr(args, "fm7", None) else (args.fm2023, "fm2023")


def cmd_build(args):
    root, game = _source(args)
    model = build_car(args.bank, args.media, args.idle, args.redline, args.et, args.donor_exh_ht, args.out,
                      args.work, root, args.gain, loudness=None if args.fm2023_level else FM4_LOUDNESS,
                      overrun_mix=args.overrun, game=game)
    sizes = sum(p.stat().st_size for p in Path(args.out, "banks").rglob("*.fsb"))
    print(f"{args.media} from {args.bank}" + (" (overrun set in the intake slot)" if model["overrun_slot"] else "")
          + ": " + "; ".join(f"{m['fm4_group']} {len(m['points'])} loops {m['points'][0]}-{m['points'][-1]} rpm, gain over "
                             f"throttle 0 / 0.5 / 1 {' / '.join(f'{d:+.1f}' for d in m['gain_db'])} dB"
                             for m in model["slots"].values())
          + f"; burbles {len(model['burbles'])}, backfires {len(model['backfires'])}; banks {sizes / 1e6:.1f} MB")
    return 0


def cmd_banks(args):
    d = fmod_dir(args.fm2023)
    for p in sorted(d.glob("*.bank")):
        if p.name.endswith(".assets.bank") or p.name.endswith(".strings.bank"):
            continue
        a = p.with_name(p.name[:-5] + ".assets.bank")
        print(f"{p.stem:32} {p.stat().st_size:9,} {a.stat().st_size if a.is_file() else 0:11,}")
    return 0


def cmd_info(args):
    root, game = _source(args)
    f = Fsb5(source_fsb5(args.bank, root, game))
    print(f"{args.bank}: {len(f.samples)} samples, mode {f.mode}")
    for i, s in enumerate(f.samples):
        print(f"  {i:3} {s['name']:48} {s['rate']} Hz ch {s['channels']} {s['length']:8} frames {s['size']:8} B")
    return 0


def _decode_job(job):
    """Worker: (bank, root, game, out dir, sample indexes) -> their WAVs; the FSB5 read once per job."""
    bank, root, game, out, idx = job
    fsb = source_fsb5(bank, root, game)
    f = Fsb5(fsb)
    setups = None if game == "fm7" else vorbis_setups(sorted({sample_setup_crc(f.samples[i]) for i in idx}), root)
    for i in idx:
        s = f.samples[i]
        a = decode_fadpcm(fsb, s) if game == "fm7" else decode_sample(fsb, s, setups)
        write_wav(Path(out) / f"{i:03d}_{s['name']}.wav", s["rate"], s["channels"], a)
    return len(idx)


def _jobs(args):
    if getattr(args, "jobs", None):
        return max(1, args.jobs)
    import jobcount
    return jobcount.default_jobs()


def _run_jobs(fn, jobs, n):
    """fn over jobs in n worker processes (in order; 1: here)."""
    if n <= 1 or len(jobs) <= 1:
        return [fn(j) for j in jobs]
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(min(n, len(jobs))) as ex:
        return list(ex.map(fn, jobs))


def _chunks(n_items, n_jobs):
    """Sample indexes split into about n_jobs balanced, interleaved chunks."""
    k = max(1, min(n_items, n_jobs))
    return [list(range(i, n_items, k)) for i in range(k)]


def cmd_decode(args):
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    root, game = _source(args)
    f = Fsb5(source_fsb5(args.bank, root, game))
    n = _jobs(args)
    _run_jobs(_decode_job, [(args.bank, root, game, str(out), c) for c in _chunks(len(f.samples), n)], n)
    print(f"{len(f.samples)} samples -> {out}")
    return 0


def _fadpcm_check_job(job):
    """Worker: (bank, root, indexes) -> (samples, frames, [names that differ]): the C decoder against the Python."""
    bank, root, idx = job
    fsb = read_fsb5_plain(bank, root)
    f = Fsb5(fsb)
    if f.mode != FSB5_FADPCM:
        raise SoundError(f"{bank}: FSB5 codec {f.mode}, not FADPCM")
    bad, frames = [], 0
    for i in idx:
        s = f.samples[i]
        data = fsb[s["data_at"]:s["data_at"] + s["size"]]
        c = sound_native.fadpcm(data, s["channels"], s["length"])
        if c is None:
            raise SoundError(f"no C FADPCM decoder ({sound_native.why or 'FM4_NATIVE_PURE / FM4_SOUND_PURE set'})")
        if c.tobytes() != _py_fadpcm(data, s["channels"], s["length"]).tobytes():
            bad.append(s["name"])
        frames += s["length"] * s["channels"]
    return len(idx), frames, bad


def cmd_fadpcm_check(args):
    """Every sample of the named FM7 banks through setup's C decoder and the Python twin: the same bytes?"""
    n = _jobs(args)
    jobs = []
    for bank in args.banks:
        f = Fsb5(read_fsb5_plain(bank, args.fm7))
        jobs += [(bank, args.fm7, c) for c in _chunks(len(f.samples), n)]
    res = _run_jobs(_fadpcm_check_job, jobs, n)
    samples, values = sum(r[0] for r in res), sum(r[1] for r in res)
    bad = [b for r in res for b in r[2]]
    print(f"FADPCM, C against Python: {len(args.banks)} banks, {samples} samples, {values:,} values; "
          + (f"{len(bad)} differ: {bad[:10]}" if bad else "every sample byte-identical"))
    return 1 if bad else 0


def _fmt_curve(pts):
    return ",".join(f"({x:g},{y:.2f}{'' if abs(s) < 1e-6 else f'~{s:.2f}'})" for x, y, s in pts)


def cmd_voices(args):
    root, game = _source(args)
    fev = open_fev(args.bank, root, game)
    names = [s["name"] for s in Fsb5(source_fsb5(args.bank, root, game)).samples]
    vs = fev.voices()
    if args.match:
        vs = [v for v in vs if re.search(args.match, names[v["sample"]])]
    for v in sorted(vs, key=lambda v: names[v["sample"]]):
        rpm = v["ap_ref"] if v["ap_param"] == "EngineRPM" else args.rpm
        line = []
        for thr in (1.0, 0.0):
            vals = fm23_values(fev, rpm, thr, args.idle, args.redline)
            paths = fev.voice_paths(v, vals)
            g = sum(p[0] for p in paths)
            line.append(f"thr {thr:g}: {20 * math.log10(g):+6.1f} dB ({len(paths)} paths)" if g > 0 else f"thr {thr:g}: off")
        cond = ", ".join(f"{n} {a:g}..{b:g}" for n, a, b in v["cond"])
        print(f"{names[v['sample']][:52]:52} {v['ap_param'] or '-':9} ref {v['ap_ref']:7g} | {' | '.join(line)} | {cond}")
    return 0


def cmd_repack(args):
    sys.path.insert(0, str(HERE))
    import fsb3to4
    bank = fsb3to4.Bank.read(args.src)
    samples = [(s.name, s.freq, s.channels, xma_sample_pcm(s)) for s in bank.samples]
    data = write_pcm_fsb4(samples)
    Path(args.dst).parent.mkdir(parents=True, exist_ok=True)
    Path(args.dst).write_bytes(data)
    print(f"{args.src}: {len(samples)} XMA samples -> {args.dst} (PCM16, {len(data):,} bytes)")
    return 0


def cmd_fsb4(args):
    for i, s in enumerate(read_fsb4(Path(args.bank).read_bytes())):
        print(f"  {i:2} {s['name']:29} {s['length']:7} frames {s['rate']:5} Hz ch {s['channels']} mode {s['mode']:#x} "
              f"loop {s['loop'][0]}-{s['loop'][1]} {s['comp']:8} B")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("banks")
    p.add_argument("--fm2023")
    p.set_defaults(fn=cmd_banks)
    fm7_help = "the folder holding an FM7 `media` folder: the bank is an FM7 car bank (FADPCM, event format 0x50)"
    p = sub.add_parser("info")
    p.add_argument("bank")
    p.add_argument("--fm2023")
    p.add_argument("--fm7", help=fm7_help)
    p.set_defaults(fn=cmd_info)
    p = sub.add_parser("decode")
    p.add_argument("bank")
    p.add_argument("out")
    p.add_argument("--fm2023")
    p.add_argument("--fm7", help=fm7_help)
    p.add_argument("--jobs", type=int, help="worker processes (default: jobcount.py's for this PC)")
    p.set_defaults(fn=cmd_decode)
    p = sub.add_parser("fadpcm-check")
    p.add_argument("banks", nargs="+")
    p.add_argument("--fm7", required=True, help=fm7_help)
    p.add_argument("--jobs", type=int, help="worker processes (default: jobcount.py's for this PC)")
    p.set_defaults(fn=cmd_fadpcm_check)
    p = sub.add_parser("voices")
    p.add_argument("bank")
    p.add_argument("--match")
    p.add_argument("--rpm", type=float, default=5000)
    p.add_argument("--idle", type=float, default=1000)
    p.add_argument("--redline", type=float, default=11000)
    p.add_argument("--fm2023")
    p.add_argument("--fm7", help=fm7_help)
    p.set_defaults(fn=cmd_voices)
    p = sub.add_parser("build")
    p.add_argument("bank")
    p.add_argument("media")
    p.add_argument("--idle", type=float, required=True)
    p.add_argument("--redline", type=float, required=True)
    p.add_argument("--et", required=True, help="the car's current ET (template: everything but the sound blocks)")
    p.add_argument("--donor-exh-ht", help="the current exhaust HT (its burble timer, exhaust noise, idle gain reset)")
    p.add_argument("--out", required=True)
    p.add_argument("--work", required=True, help="cache: the decrypted FSB5 and decoded samples")
    p.add_argument("--gain", type=float, default=1.0)
    p.add_argument("--overrun", choices=("all", "exhaust"), default="all",
                   help="what the overrun slot holds: FM2023's whole closed-throttle mix (default) or its exhaust only")
    p.add_argument("--fm2023-level", action="store_true",
                   help="keep FM2023's own loudness over the revs (no FM4 loudness step, no limiter)")
    p.add_argument("--fm2023")
    p.add_argument("--fm7", help=fm7_help)
    p.set_defaults(fn=cmd_build)
    p = sub.add_parser("repack")
    p.add_argument("src")
    p.add_argument("dst")
    p.set_defaults(fn=cmd_repack)
    p = sub.add_parser("fsb4")
    p.add_argument("bank")
    p.set_defaults(fn=cmd_fsb4)
    args = ap.parse_args(argv)
    try:
        return args.fn(args)
    except SoundError as e:
        raise SystemExit(f"error: {e}")


if __name__ == "__main__":
    sys.exit(main())
