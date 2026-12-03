/* fm4lzx: the LZX decoder of Forza's zip archives (compression method 21, XMemCompress framing) in the
 * small C library fm4native (with fm4arcade.c) for scripts\data\fzip.py. fzip.py loads it with
 * ctypes when it is present
 * and keeps its pure-Python decoder as the fallback and the reference; this file is a line-for-line
 * equivalent of fzip.lzx_decompress, written from the LZX format description (Microsoft's
 * "LZX DELTA Compression and Decompression" [MS-PATCH], the CAB SDK's LZXFMT.DOC) and fzip.py itself.
 *
 * Plain portable C99: no Python headers, no platform APIs. The same file builds a DLL (Windows), .so
 * (Linux) or .dylib (macOS).
 *
 * The stream (fzip.py's docstring has the details): chunks of `FF <u16 BE frame size> <u16 BE chunk
 * size>` (a frame shorter than 0x8000) or `<u16 BE chunk size>` (a 0x8000 frame), each followed by its
 * payload; the bit buffer restarts with every chunk, the LZX state never resets. Behaviour kept
 * identical to fzip.py, quirks included:
 *   - block headers and tree lengths read bytes past the chunk as zero;
 *   - the verbatim / aligned fast path reads whole 16-bit words from the chunk (a trailing odd byte is
 *     not part of them) and zero words after them;
 *   - an uncompressed block is preceded by 1..16 bits of padding up to a boundary of the bit stream's
 *     16-bit words and has no pad byte after an odd length, so the next block's words start at an odd
 *     byte;
 *   - Intel E8 translation runs after the whole stream, over each frame recorded for it.
 * Malformed input returns an error message (fzip.py raises LzxError with it). */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* FM4NATIVE_STATIC: built into FM4ever Setup itself (core/src/studio_kit.cpp), not exported*/
#if defined(FM4NATIVE_STATIC)
#define FM4LZX_API
#elif defined(_WIN32)
#define FM4LZX_API __declspec(dllexport)
#else
#define FM4LZX_API __attribute__((visibility("default")))
#endif

#define FRAME 0x8000
#define PRETREE_SYMS 20
#define ALIGNED_SYMS 8
#define LENGTH_SYMS 249
#define MAX_MAIN_SYMS (256 + 50 * 8)
#define MAX_TABLE_BITS 16

/* The library's interface version: fzip.py checks it before use. */
#define FM4LZX_VERSION 1

typedef struct {
  uint16_t main_table[1u << MAX_TABLE_BITS];
  uint16_t len_table[1u << MAX_TABLE_BITS];
  uint16_t aligned_table[1u << MAX_TABLE_BITS];
  uint16_t pre_table[1u << MAX_TABLE_BITS];
  uint8_t main_lens[MAX_MAIN_SYMS];
  uint8_t len_lens[LENGTH_SYMS];
  uint8_t aligned_lens[ALIGNED_SYMS];
  uint8_t pre_lens[PRETREE_SYMS];
  /* position slot -> extra bits and base offset (LZX "position footer" tables), as fzip.py builds them */
  uint8_t extra_bits[52];
  uint32_t position_base[52];
  int main_max, len_max, aligned_max, pre_max;
  char* err;
  size_t err_size;
} State;

static void init_position_tables(State* s) {
  int i, j = 0;
  uint32_t b = 0;
  for (i = 0; i < 52; i += 2) {
    s->extra_bits[i] = (uint8_t)j;
    s->extra_bits[i + 1] = (uint8_t)j;
    if (i != 0 && j < 17) ++j;
  }
  for (i = 0; i < 52; ++i) {
    s->position_base[i] = b;
    b += 1u << s->extra_bits[i];
  }
}

static int fail(State* s, const char* fmt, unsigned long long a, unsigned long long b) {
  if (s->err && s->err_size) snprintf(s->err, s->err_size, fmt, a, b);
  return -1;
}

/* Canonical Huffman decode table: index = the next `maxlen` bits (MSB first) -> symbol. *maxlen = 0 is an
 * empty tree (fzip.py's None). */
static int build(State* s, const uint8_t* lens, int n, uint16_t* table, int* maxlen, const char* what) {
  int m = 0, len, sym;
  uint32_t pos = 0, size;
  for (sym = 0; sym < n; ++sym)
    if (lens[sym] > m) m = lens[sym];
  *maxlen = m;
  if (m == 0) return 0;
  size = 1u << m;
  for (len = 1; len <= m; ++len) {
    const uint32_t span = 1u << (m - len);
    for (sym = 0; sym < n; ++sym) {
      if (lens[sym] != len) continue;
      if (pos + span > size) {
        if (s->err && s->err_size) snprintf(s->err, s->err_size, "%s tree is not a complete prefix code", what);
        return -1;
      }
      for (uint32_t k = 0; k < span; ++k) table[pos + k] = (uint16_t)sym;
      pos += span;
    }
  }
  if (pos != size) {
    if (s->err && s->err_size) snprintf(s->err, s->err_size, "%s tree is not a complete prefix code", what);
    return -1;
  }
  return 0;
}

/* MSB-first bit reader over little-endian 16-bit words (block headers and tree lengths); bytes past the
 * chunk read as zero. */
typedef struct {
  const uint8_t* d;
  size_t n;
  size_t pos;   /* next byte to load */
  uint64_t buf; /* unread bits are the low `cnt` bits */
  int cnt;
} Bits;

static inline void bits_fill(Bits* b) {
  const size_t p = b->pos;
  const uint32_t w = (uint32_t)(p < b->n ? b->d[p] : 0) | ((uint32_t)(p + 1 < b->n ? b->d[p + 1] : 0) << 8);
  b->buf = ((b->buf & ((1ull << b->cnt) - 1)) << 16) | w;
  b->cnt += 16;
  b->pos = p + 2;
}

static inline uint32_t bits_read(Bits* b, int n) {
  while (b->cnt < n) bits_fill(b);
  b->cnt -= n;
  return (uint32_t)((b->buf >> b->cnt) & ((1ull << n) - 1));
}

static inline int bits_sym(Bits* b, const uint16_t* table, int maxlen, const uint8_t* lens) {
  int sym;
  while (b->cnt < maxlen) bits_fill(b);
  sym = table[(b->buf >> (b->cnt - maxlen)) & ((1ull << maxlen) - 1)];
  b->cnt -= lens[sym];
  return sym;
}

/* Code lengths lens[first:last], delta-coded against their previous values. */
static int read_lens(State* s, Bits* br, uint8_t* lens, int first, int last) {
  int i, x = first;
  for (i = 0; i < PRETREE_SYMS; ++i) s->pre_lens[i] = (uint8_t)bits_read(br, 4);
  if (build(s, s->pre_lens, PRETREE_SYMS, s->pre_table, &s->pre_max, "pre")) return -1;
  if (s->pre_max == 0) return fail(s, "empty pre-tree", 0, 0);
  while (x < last) {
    int z = bits_sym(br, s->pre_table, s->pre_max, s->pre_lens);
    int n, k;
    if (z == 17) {
      n = (int)bits_read(br, 4) + 4;
      if (x + n > last) return fail(s, "code-length run overflows the tree", 0, 0);
      for (k = 0; k < n; ++k) lens[x + k] = 0;
      x += n;
    } else if (z == 18) {
      n = (int)bits_read(br, 5) + 20;
      if (x + n > last) return fail(s, "code-length run overflows the tree", 0, 0);
      for (k = 0; k < n; ++k) lens[x + k] = 0;
      x += n;
    } else if (z == 19) {
      int v;
      n = (int)bits_read(br, 1) + 4;
      z = bits_sym(br, s->pre_table, s->pre_max, s->pre_lens);
      if (x + n > last) return fail(s, "code-length run overflows the tree", 0, 0);
      v = ((int)lens[x] - z) % 17;
      if (v < 0) v += 17;
      for (k = 0; k < n; ++k) lens[x + k] = (uint8_t)v;
      x += n;
    } else {
      int v = ((int)lens[x] - z) % 17;
      if (v < 0) v += 17;
      lens[x] = (uint8_t)v;
      x += 1;
    }
  }
  return 0;
}

static int position_slots(int window_bits) {
  switch (window_bits) {
    case 15: return 30;
    case 16: return 32;
    case 17: return 34;
    case 18: return 36;
    case 19: return 38;
    case 20: return 42;
    case 21: return 50;
    default: return 0;
  }
}

typedef struct {
  size_t start, size;
} IntelFrame;

static int decompress(State* s, const uint8_t* src, size_t n_src, uint8_t* out, size_t out_size, int window_bits,
                      int32_t* stats) {
  const int slots = position_slots(window_bits);
  const int main_syms = 256 + (slots << 3);
  const uint64_t window = 1ull << window_bits;
  size_t opos = 0, sp = 0;
  uint32_t r0 = 1, r1 = 1, r2 = 1;
  int block_type = 0;
  uint32_t block_length = 0, block_remaining = 0;
  int header_read = 0, intel_started = 0;
  uint32_t intel_size = 0;
  IntelFrame* intel_frames = NULL;
  size_t n_intel = 0, cap_intel = 0;
  uint32_t frame_no = 0;
  int rc = -1;

  if (!slots) return fail(s, "unsupported window size %llu%.0llu", (unsigned long long)window_bits, 0);
  memset(s->main_lens, 0, sizeof(s->main_lens));
  memset(s->len_lens, 0, sizeof(s->len_lens));
  memset(s->aligned_lens, 0, sizeof(s->aligned_lens));
  s->main_max = s->len_max = s->aligned_max = 0;

  while (opos < out_size) {
    size_t frame_size, csize, frame_start, frame_end, bp, clen;
    const uint8_t* chunk;
    uint64_t bitbuf = 0;
    int bitcnt = 0;
    if (sp + 2 > n_src) {
      fail(s, "compressed data ends at output offset 0x%llx of 0x%llx", opos, out_size);
      goto done;
    }
    if (src[sp] == 0xFF) {
      if (sp + 5 > n_src) {
        fail(s, "truncated chunk header", 0, 0);
        goto done;
      }
      frame_size = ((size_t)src[sp + 1] << 8) | src[sp + 2];
      csize = ((size_t)src[sp + 3] << 8) | src[sp + 4];
      sp += 5;
    } else {
      frame_size = FRAME;
      csize = ((size_t)src[sp] << 8) | src[sp + 1];
      sp += 2;
    }
    if (csize == 0 || frame_size == 0 || sp + csize > n_src) {
      if (s->err && s->err_size)
        snprintf(s->err, s->err_size, "bad chunk header at 0x%llx (frame 0x%llx, size 0x%llx)", (unsigned long long)sp,
                 (unsigned long long)frame_size, (unsigned long long)csize);
      goto done;
    }
    if (frame_size > out_size - opos) {
      fail(s, "frame larger than the remaining output", 0, 0);
      goto done;
    }
    chunk = src + sp;
    clen = csize;
    sp += csize;
    frame_start = opos;
    frame_end = opos + frame_size;
    bp = 0;

    while (opos < frame_end) {
      size_t this_run, run_end;
      if (block_remaining == 0) {
        /* ---- block header (bit-level) ---- */
        Bits br;
        br.d = chunk;
        br.n = clen;
        br.pos = bp;
        br.buf = bitbuf;
        br.cnt = bitcnt;
        if (!header_read) {
          header_read = 1;
          if (bits_read(&br, 1)) {
            const uint32_t hi = bits_read(&br, 16);
            intel_size = (hi << 16) | bits_read(&br, 16);
          }
        }
        block_type = (int)bits_read(&br, 3);
        {
          const uint32_t hi = bits_read(&br, 16);
          block_length = (hi << 8) | bits_read(&br, 8);
        }
        block_remaining = block_length;
        if (stats && block_type >= 1 && block_type <= 3) stats[block_type] += 1;
        if (block_type == 1 || block_type == 2) {
          int i;
          if (block_type == 2) {
            for (i = 0; i < ALIGNED_SYMS; ++i) s->aligned_lens[i] = (uint8_t)bits_read(&br, 3);
            if (build(s, s->aligned_lens, ALIGNED_SYMS, s->aligned_table, &s->aligned_max, "aligned")) goto done;
          }
          if (read_lens(s, &br, s->main_lens, 0, 256)) goto done;
          if (read_lens(s, &br, s->main_lens, 256, main_syms)) goto done;
          if (build(s, s->main_lens, main_syms, s->main_table, &s->main_max, "main")) goto done;
          if (s->main_max == 0) {
            fail(s, "empty main tree", 0, 0);
            goto done;
          }
          if (s->main_lens[0xE8]) intel_started = 1;
          if (read_lens(s, &br, s->len_lens, 0, LENGTH_SYMS)) goto done;
          if (build(s, s->len_lens, LENGTH_SYMS, s->len_table, &s->len_max, "length")) goto done;
          /* hand the unread bits over to the fast loop below */
          bitbuf = br.buf;
          bitcnt = br.cnt;
          bp = br.pos;
        } else if (block_type == 3) {
          long long used;
          size_t grid;
          intel_started = 1;
          /* 1..16 bits of padding up to the next boundary of the bit stream's own 16-bit words, then R0 R1 R2.
           * The words start at the chunk's first byte, or after an odd-length
           * uncompressed block at an odd byte: br.pos has their parity.*/
          grid = br.pos & 1;
          used = (long long)br.pos * 8 - br.cnt - 8 * (long long)grid;
          bp = grid + (size_t)((used + 16 - (used & 15)) >> 3);
          if (bp + 12 > clen) {
            fail(s, "truncated uncompressed block header", 0, 0);
            goto done;
          }
          r0 = (uint32_t)chunk[bp] | ((uint32_t)chunk[bp + 1] << 8) | ((uint32_t)chunk[bp + 2] << 16) |
               ((uint32_t)chunk[bp + 3] << 24);
          r1 = (uint32_t)chunk[bp + 4] | ((uint32_t)chunk[bp + 5] << 8) | ((uint32_t)chunk[bp + 6] << 16) |
               ((uint32_t)chunk[bp + 7] << 24);
          r2 = (uint32_t)chunk[bp + 8] | ((uint32_t)chunk[bp + 9] << 8) | ((uint32_t)chunk[bp + 10] << 16) |
               ((uint32_t)chunk[bp + 11] << 24);
          bp += 12;
          bitbuf = 0;
          bitcnt = 0;
        } else {
          fail(s, "bad block type %llu at output offset 0x%llx", (unsigned long long)block_type, opos);
          goto done;
        }
        if (block_length == 0) {
          fail(s, "zero-length block", 0, 0);
          goto done;
        }
      }

      this_run = block_remaining < frame_end - opos ? block_remaining : frame_end - opos;
      run_end = opos + this_run;

      if (block_type == 3) {
        if (bp + this_run > clen) {
          fail(s, "uncompressed block runs past the chunk", 0, 0);
          goto done;
        }
        memcpy(out + opos, chunk + bp, this_run);
        bp += this_run;
        opos = run_end;
        block_remaining -= (uint32_t)this_run; /* no pad byte after an odd length*/
        continue;
      }

      {
        /* ---- verbatim / aligned-offset block: the hot loop ---- */
        size_t nwords, wp = 0, over;
        const uint8_t* wbase;
        const int main_max = s->main_max, len_max = s->len_max, aligned_max = s->aligned_max;
        const uint64_t main_mask = (1ull << main_max) - 1;
        const uint64_t len_mask = (1ull << len_max) - 1;
        const uint64_t aligned_mask = (1ull << aligned_max) - 1;
        const int is_aligned = block_type == 2;
        if (bp > clen) {
          fail(s, "compressed chunk exhausted at output offset 0x%llx%.0llu", opos, 0);
          goto done;
        }
        nwords = (clen - bp) >> 1;
        wbase = chunk + bp;
/* The next 16-bit word; zero after the chunk's words (fzip.py pads 40 of them; reading further is an
 * error there too). */
#define NEXT_WORD()                                                                        \
  do {                                                                                     \
    uint32_t w_;                                                                           \
    if (wp < nwords) {                                                                     \
      w_ = (uint32_t)wbase[2 * wp] | ((uint32_t)wbase[2 * wp + 1] << 8);                   \
    } else if (wp < nwords + 40) {                                                         \
      w_ = 0;                                                                              \
    } else {                                                                               \
      fail(s, "compressed chunk exhausted at output offset 0x%llx%.0llu", opos, 0);        \
      goto done;                                                                           \
    }                                                                                      \
    bitbuf = ((bitbuf & 0xFFFF) << 16) | w_;                                               \
    wp += 1;                                                                               \
    bitcnt += 16;                                                                          \
  } while (0)

        while (opos < run_end) {
          int sym, length, slot;
          uint32_t off;
          size_t start, end;
          if (bitcnt < 16) NEXT_WORD();
          sym = s->main_table[(bitbuf >> (bitcnt - main_max)) & main_mask];
          bitcnt -= s->main_lens[sym];
          if (sym < 256) {
            out[opos++] = (uint8_t)sym;
            continue;
          }
          sym -= 256;
          length = sym & 7;
          slot = sym >> 3;
          if (length == 7) {
            int ls;
            if (len_max == 0) {
              fail(s, "length symbol with an empty length tree", 0, 0);
              goto done;
            }
            if (bitcnt < 16) NEXT_WORD();
            ls = s->len_table[(bitbuf >> (bitcnt - len_max)) & len_mask];
            bitcnt -= s->len_lens[ls];
            length += ls;
          }
          length += 2;
          if (slot > 2) {
            int eb = s->extra_bits[slot];
            off = s->position_base[slot] - 2;
            if (!is_aligned || eb < 3) {
              if (eb) {
                while (bitcnt < eb) NEXT_WORD();
                bitcnt -= eb;
                off += (uint32_t)((bitbuf >> bitcnt) & ((1ull << eb) - 1));
              }
            } else {
              int as;
              eb -= 3;
              if (eb) {
                while (bitcnt < eb) NEXT_WORD();
                bitcnt -= eb;
                off += (uint32_t)((bitbuf >> bitcnt) & ((1ull << eb) - 1)) << 3;
              }
              if (aligned_max == 0) {
                fail(s, "aligned symbol with an empty aligned tree", 0, 0);
                goto done;
              }
              if (bitcnt < 16) NEXT_WORD();
              as = s->aligned_table[(bitbuf >> (bitcnt - aligned_max)) & aligned_mask];
              bitcnt -= s->aligned_lens[as];
              off += (uint32_t)as;
            }
            r2 = r1;
            r1 = r0;
            r0 = off;
          } else if (slot == 0) {
            off = r0;
          } else if (slot == 1) {
            off = r1;
            r1 = r0;
            r0 = off;
          } else {
            off = r2;
            r2 = r0;
            r0 = off;
          }
          if ((size_t)off > opos || (uint64_t)off > window) {
            fail(s, "match offset 0x%llx out of range at output offset 0x%llx", off, opos);
            goto done;
          }
          if (off == 0) {
            fail(s, "match offset 0x%llx out of range at output offset 0x%llx", off, opos);
            goto done;
          }
          start = opos - off;
          end = opos + (size_t)length;
          if (end > frame_end) {
            fail(s, "match crosses the frame end at output offset 0x%llx%.0llu", opos, 0);
            goto done;
          }
          /* a forward byte copy: the same bytes as fzip.py's slice copies for every offset */
          if ((size_t)off >= (size_t)length) {
            memcpy(out + opos, out + start, (size_t)length);
          } else {
            size_t k;
            for (k = 0; k < (size_t)length; ++k) out[opos + k] = out[start + k];
          }
          opos = end;
        }
#undef NEXT_WORD
        if (wp > nwords + 2) {
          fail(s, "compressed chunk exhausted at output offset 0x%llx%.0llu", opos, 0);
          goto done;
        }
        bp += wp * 2;
        over = opos - run_end;
        if (over > (size_t)(block_remaining - this_run)) {
          fail(s, "match crosses the block end", 0, 0);
          goto done;
        }
        block_remaining -= (uint32_t)(this_run + over);
      }
    }

    if (intel_size && intel_started && frame_no < 32768 && frame_size > 10) {
      if (n_intel == cap_intel) {
        size_t cap = cap_intel ? cap_intel * 2 : 64;
        IntelFrame* p = (IntelFrame*)realloc(intel_frames, cap * sizeof(IntelFrame));
        if (!p) {
          fail(s, "out of memory", 0, 0);
          goto done;
        }
        intel_frames = p;
        cap_intel = cap;
      }
      intel_frames[n_intel].start = frame_start;
      intel_frames[n_intel].size = frame_size;
      ++n_intel;
    }
    ++frame_no;
  }

  /* Intel E8 call translation (never seen enabled in FM4 archives; as fzip.py, after the whole stream
   * because matches refer to the untranslated window). */
  {
    size_t f;
    for (f = 0; f < n_intel; ++f) {
      size_t p = intel_frames[f].start;
      const size_t stop = intel_frames[f].start + intel_frames[f].size - 10;
      while (p < stop) {
        const uint8_t* hit = (const uint8_t*)memchr(out + p, 0xE8, stop - p);
        long long cur, absolute, rel;
        if (!hit) break;
        p = (size_t)(hit - out);
        cur = (long long)p;
        absolute = (long long)(int32_t)((uint32_t)out[p + 1] | ((uint32_t)out[p + 2] << 8) |
                                        ((uint32_t)out[p + 3] << 16) | ((uint32_t)out[p + 4] << 24));
        if (-cur <= absolute && absolute < (long long)intel_size) {
          rel = absolute >= 0 ? absolute - cur : absolute + (long long)intel_size;
          if (rel < INT32_MIN || rel > INT32_MAX) {
            fail(s, "E8 translation out of range at output offset 0x%llx%.0llu", (unsigned long long)p, 0);
            goto done;
          }
          {
            const uint32_t u = (uint32_t)(int32_t)rel;
            out[p + 1] = (uint8_t)u;
            out[p + 2] = (uint8_t)(u >> 8);
            out[p + 3] = (uint8_t)(u >> 16);
            out[p + 4] = (uint8_t)(u >> 24);
          }
        }
        p += 5;
      }
    }
  }
  if (stats && intel_size) stats[0] += 1;
  rc = 0;
done:
  free(intel_frames);
  return rc;
}

FM4LZX_API int fm4lzx_version(void) { return FM4LZX_VERSION; }

/* Decompresses one XMemCompress LZX stream (src, chunked) into out (exactly out_size bytes).
 * stats (optional, 4 counters): [0] += 1 when the stream uses E8 translation, [1..3] += the verbatim /
 * aligned / uncompressed blocks read. Returns 0, or -1 with a message in err (when err_size > 0). */
FM4LZX_API int fm4lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* out, size_t out_size,
                                 int window_bits, int32_t* stats, char* err, size_t err_size) {
  State* s;
  int rc;
  if (err && err_size) err[0] = 0;
  s = (State*)malloc(sizeof(State));
  if (!s) {
    if (err && err_size) snprintf(err, err_size, "out of memory");
    return -1;
  }
  init_position_tables(s);
  s->err = err;
  s->err_size = err_size;
  rc = decompress(s, src, src_size, out, out_size, window_bits, stats);
  free(s);
  return rc;
}
