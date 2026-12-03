/* fm4lzxenc: the LZX encoder for Forza's zip archives (compression method 21, XMemCompress framing) in the
 * C library fm4native, for scripts\data\fzip.py. fzip.py loads it with ctypes when it is
 * present and keeps a pure-Python encoder (fzip.lzx_compress_py) as the fallback and the
 * reference: both give the same bytes. Written from the LZX format description (Microsoft's
 * "LZX DELTA Compression and Decompression" [MS-PATCH], the CAB SDK's LZXFMT.DOC) and the
 * framing FM4's own archives use (fzip.py's docstring); no other encoder's code.
 *
 * Plain portable C99: no Python headers, no platform APIs.
 *
 * The stream, as FM4's archives have it:
 *   - one chunk per 32 KB frame of output: `<u16 BE chunk size>` + payload, except the LAST frame (1..0x8000
 *     bytes, a full one too), which is `FF <u16 BE frame size> <u16 BE chunk size>` + payload; then five zero
 *     bytes. The bit buffer restarts with every chunk (each payload is whole 16-bit little-endian words).
 *   - window 128 KB (34 position slots, a main tree of 528 symbols); no Intel E8 translation (the first frame's
 *     flag bit is 0); the state (repeated offsets, previous code lengths) carries across frames.
 *   - one verbatim block per frame, its trees built from that frame's symbols; no aligned-offset or
 *     uncompressed blocks (FM4's own streams never use uncompressed ones).
 * The match finder: hash chains over 3-byte prefixes (every position inserted), the three repeated offsets
 * tried first, one-step lazy evaluation repeated while the next position scores higher. Every rule below is
 * mirrored step for step in fzip.lzx_compress_py: a change here needs the same change there. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* FM4NATIVE_STATIC: built into FM4ever Setup itself (core/src/studio_kit.cpp), not exported*/
#if defined(FM4NATIVE_STATIC)
#define FM4LZXENC_API
#elif defined(_WIN32)
#define FM4LZXENC_API __declspec(dllexport)
#else
#define FM4LZXENC_API __attribute__((visibility("default")))
#endif

/* The interface version: fzip.py checks it before use. */
#define FM4LZXENC_VERSION 1

#define WBITS 17
#define WSIZE (1u << WBITS)
#define WMASK (WSIZE - 1u)
#define MAX_OFF (WSIZE - 3u) /* the largest offset the 34 position slots reach */
#define FRAME 0x8000u
#define MIN_MATCH 3u
#define MAX_MATCH 257u
#define HASH_BITS 16
#define HASH_SIZE (1u << HASH_BITS)
#define TOO_FAR 8192u /* a 3-byte match farther back than this costs more than three literals */
#define MAIN_SYMS (256 + 34 * 8)
#define LEN_SYMS 249
#define PRE_SYMS 20
#define MAX_SYMS MAIN_SYMS
#define NONE 0xFFFFFFFFu
#define CHUNK_CAP (3u * FRAME) /* a frame's payload never comes near this (about 9 bits a byte at most) */

typedef struct {
  uint16_t main_sym;
  int16_t len_sym; /* -1: none */
  uint8_t extra_n;
  uint32_t extra;
} Token;

typedef struct {
  const uint8_t* src;
  uint32_t n;
  uint32_t head[HASH_SIZE];
  uint32_t prev[WSIZE];
  uint32_t inserted; /* positions below this are in the chains */
  uint32_t r[3];
  int chain, nice;
  Token tok[FRAME];
  uint32_t ntok;
  uint8_t main_prev[MAIN_SYMS], len_prev[LEN_SYMS];
  /* bit writer */
  uint8_t* out;
  uint32_t out_len, out_cap;
  uint64_t acc;
  int nbits;
  int overflow;
  uint8_t extra_bits[52];
  uint32_t position_base[52];
} Enc;

static void init_position_tables(Enc* e) {
  int i, j = 0;
  uint32_t b = 0;
  for (i = 0; i < 52; i += 2) {
    e->extra_bits[i] = (uint8_t)j;
    e->extra_bits[i + 1] = (uint8_t)j;
    if (i != 0 && j < 17) ++j;
  }
  for (i = 0; i < 52; ++i) {
    e->position_base[i] = b;
    b += 1u << e->extra_bits[i];
  }
}

/* ---- match finder ---- */

static inline uint32_t hash3(const uint8_t* p) {
  const uint32_t v = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
  return (uint32_t)(v * 0x9E3779B1u) >> (32 - HASH_BITS);
}

static inline void insert_upto(Enc* e, uint32_t upto) {
  while (e->inserted < upto) {
    const uint32_t p = e->inserted++;
    if (p + 3 <= e->n) {
      const uint32_t h = hash3(e->src + p);
      e->prev[p & WMASK] = e->head[h];
      e->head[h] = p;
    }
  }
}

static inline uint32_t match_len(const uint8_t* a, const uint8_t* b, uint32_t limit) {
  uint32_t i = 0;
  while (i + 8 <= limit) {
    uint64_t x, y;
    memcpy(&x, a + i, 8);
    memcpy(&y, b + i, 8);
    if (x != y) {
      while (a[i] == b[i]) ++i; /* the first differing byte, in memory order on any byte order */
      return i;
    }
    i += 8;
  }
  while (i < limit && a[i] == b[i]) ++i;
  return i;
}

/* The longest earlier match at p (positions < p are in the chains), up to `limit` bytes: its length (0: none
 * of MIN_MATCH or more) and distance. */
static uint32_t find_main(Enc* e, uint32_t p, uint32_t limit, uint32_t* dist) {
  const uint8_t* src = e->src;
  uint32_t cand, best = MIN_MATCH - 1, bestd = 0;
  int chain = e->chain;
  const uint32_t nice = (uint32_t)e->nice < limit ? (uint32_t)e->nice : limit;
  if (limit < MIN_MATCH || p + 3 > e->n) return 0;
  cand = e->head[hash3(src + p)];
  while (cand != NONE && chain-- > 0) {
    const uint32_t d = p - cand;
    if (d > MAX_OFF) break;
    if (src[cand + best] == src[p + best]) {
      const uint32_t l = match_len(src + cand, src + p, limit);
      if (l > best) {
        best = l;
        bestd = d;
        if (l >= nice) break;
      }
    }
    cand = e->prev[cand & WMASK];
  }
  if (best < MIN_MATCH) return 0;
  if (best == MIN_MATCH && bestd > TOO_FAR) return 0;
  *dist = bestd;
  return best;
}

typedef struct {
  uint32_t len;   /* 0: a literal */
  uint32_t score; /* lazy evaluation compares these */
  int rep;        /* 0..2: a repeated offset; -1: a new offset */
  uint32_t dist;
} Choice;

static Choice choose(Enc* e, uint32_t p, uint32_t frame_end) {
  Choice c;
  uint32_t limit = frame_end - p, ml = 0, md = 0, rl = 0, rs;
  int ri = 0, i;
  c.len = 0;
  c.score = 0;
  c.rep = -1;
  c.dist = 0;
  if (limit > MAX_MATCH) limit = MAX_MATCH;
  if (limit < 2) return c;
  ml = find_main(e, p, limit, &md);
  for (i = 0; i < 3; ++i) {
    const uint32_t r = e->r[i];
    if (r <= p) {
      const uint32_t l = match_len(e->src + p - r, e->src + p, limit);
      if (l > rl) {
        rl = l;
        ri = i;
      }
    }
  }
  rs = rl + (rl >= 3 ? 1u : 0u);
  if (rl >= 2 && rs >= ml) {
    c.len = rl;
    c.score = rs;
    c.rep = ri;
  } else if (ml >= MIN_MATCH) {
    c.len = ml;
    c.score = ml;
    c.dist = md;
  }
  return c;
}

static inline void emit_literal(Enc* e, uint8_t b) {
  Token* t = &e->tok[e->ntok++];
  t->main_sym = b;
  t->len_sym = -1;
  t->extra_n = 0;
  t->extra = 0;
}

static void emit_match(Enc* e, const Choice* c) {
  Token* t = &e->tok[e->ntok++];
  uint32_t fmt, slot, lh;
  if (c->rep >= 0) {
    fmt = (uint32_t)c->rep;
    if (c->rep == 1) {
      const uint32_t x = e->r[0];
      e->r[0] = e->r[1];
      e->r[1] = x;
    } else if (c->rep == 2) {
      const uint32_t x = e->r[0];
      e->r[0] = e->r[2];
      e->r[2] = x;
    }
  } else {
    fmt = c->dist + 2;
    e->r[2] = e->r[1];
    e->r[1] = e->r[0];
    e->r[0] = c->dist;
  }
  if (fmt < 4) {
    slot = fmt;
  } else {
    uint32_t hb = 31;
    while (!(fmt >> hb)) --hb;
    slot = 2 * hb + ((fmt >> (hb - 1)) & 1u);
  }
  lh = c->len - 2 < 7 ? c->len - 2 : 7;
  t->main_sym = (uint16_t)(256 + (slot << 3) + lh);
  t->len_sym = lh == 7 ? (int16_t)(c->len - 9) : (int16_t)-1;
  if (slot > 2) {
    t->extra_n = e->extra_bits[slot];
    t->extra = fmt - e->position_base[slot];
  } else {
    t->extra_n = 0;
    t->extra = 0;
  }
}

/* The tokens of one frame [start, end). */
static void tokenize(Enc* e, uint32_t start, uint32_t end) {
  uint32_t p = start;
  e->ntok = 0;
  while (p < end) {
    Choice cur;
    insert_upto(e, p);
    cur = choose(e, p, end);
    if (cur.len == 0) {
      emit_literal(e, e->src[p]);
      ++p;
      continue;
    }
    while (cur.len < (uint32_t)e->nice && p + 1 < end) {
      Choice nxt;
      insert_upto(e, p + 1);
      nxt = choose(e, p + 1, end);
      if (nxt.score > cur.score) {
        emit_literal(e, e->src[p]);
        ++p;
        cur = nxt;
        continue;
      }
      break;
    }
    emit_match(e, &cur);
    p += cur.len;
  }
}

/* ---- Huffman code lengths ---- */

typedef struct {
  uint32_t freq;
  uint32_t sym;
} Leaf;

static int leaf_cmp(const void* a, const void* b) {
  const Leaf* x = (const Leaf*)a;
  const Leaf* y = (const Leaf*)b;
  if (x->freq != y->freq) return x->freq < y->freq ? -1 : 1;
  return x->sym < y->sym ? -1 : (x->sym > y->sym ? 1 : 0);
}

/* Code lengths for freq[0..n) of at most `limit` bits; at least two symbols get a code (the decoders want a
 * complete prefix code), so unused low symbols are given a count of 1 when fewer than two are used. */
static void huffman_lengths(const uint32_t* freq_in, int n, int limit, uint8_t* lens) {
  uint32_t freq[MAX_SYMS];
  Leaf leaves[MAX_SYMS];
  uint32_t weight[2 * MAX_SYMS];
  int parent[2 * MAX_SYMS];
  int depth[2 * MAX_SYMS];
  int bl_count[2 * MAX_SYMS + 2];
  int m = 0, used = 0, i, j, k, maxd = 0, idx, len;
  for (i = 0; i < n; ++i) {
    freq[i] = freq_in[i];
    if (freq[i]) ++used;
  }
  for (i = 0; i < n && used < 2; ++i) {
    if (!freq[i]) {
      freq[i] = 1;
      ++used;
    }
  }
  for (i = 0; i < n; ++i) {
    lens[i] = 0;
    if (freq[i]) {
      leaves[m].freq = freq[i];
      leaves[m].sym = (uint32_t)i;
      ++m;
    }
  }
  qsort(leaves, (size_t)m, sizeof(Leaf), leaf_cmp);
  for (i = 0; i < m; ++i) weight[i] = leaves[i].freq;
  /* two queues: the sorted leaves and the internal nodes (made in order of weight) */
  i = 0;
  j = m;
  for (k = m; k < 2 * m - 1; ++k) {
    int c[2], t;
    for (t = 0; t < 2; ++t) {
      if (i < m && (j >= k || weight[i] <= weight[j]))
        c[t] = i++;
      else
        c[t] = j++;
    }
    weight[k] = weight[c[0]] + weight[c[1]];
    parent[c[0]] = k;
    parent[c[1]] = k;
  }
  depth[2 * m - 2] = 0;
  for (k = 2 * m - 3; k >= 0; --k) depth[k] = depth[parent[k]] + 1;
  for (k = 0; k <= 2 * m; ++k) bl_count[k] = 0;
  for (k = 0; k < m; ++k) {
    ++bl_count[depth[k]];
    if (depth[k] > maxd) maxd = depth[k];
  }
  /* lengths over the limit folded back in, keeping the code complete */
  for (k = maxd; k > limit; --k) {
    while (bl_count[k] > 0) {
      int jj = k - 2;
      while (bl_count[jj] == 0) --jj;
      bl_count[k] -= 2;
      bl_count[k - 1] += 1;
      bl_count[jj + 1] += 2;
      bl_count[jj] -= 1;
    }
  }
  if (maxd > limit) maxd = limit;
  /* the longest codes to the least frequent symbols (ties: the lower symbol first) */
  idx = 0;
  for (len = maxd; len >= 1; --len) {
    for (k = 0; k < bl_count[len]; ++k) lens[leaves[idx++].sym] = (uint8_t)len;
  }
}

static void canonical_codes(const uint8_t* lens, int n, uint32_t* codes) {
  uint32_t code = 0;
  int len, s;
  for (len = 1; len <= 16; ++len) {
    for (s = 0; s < n; ++s)
      if (lens[s] == len) codes[s] = code++;
    code <<= 1;
  }
}

/* ---- bit writer: MSB first into 16-bit little-endian words ---- */

static inline void put_bits(Enc* e, uint32_t v, int n) {
  if (!n) return;
  e->acc = (e->acc << n) | (uint64_t)v;
  e->nbits += n;
  while (e->nbits >= 16) {
    const uint32_t w = (uint32_t)(e->acc >> (e->nbits - 16)) & 0xFFFFu;
    e->nbits -= 16;
    if (e->out_len + 2 > e->out_cap) {
      e->overflow = 1;
    } else {
      e->out[e->out_len++] = (uint8_t)w;
      e->out[e->out_len++] = (uint8_t)(w >> 8);
    }
  }
  e->acc &= (e->nbits ? ((1ull << e->nbits) - 1) : 0);
}

static void flush_bits(Enc* e) {
  if (e->nbits) put_bits(e, 0, 16 - e->nbits);
}

/* One tree section's code lengths new[first:last), delta-coded against prev[] through its own pre-tree. */
static void write_lengths(Enc* e, const uint8_t* nw, const uint8_t* prev, int first, int last) {
  uint8_t ops[MAX_SYMS * 2];
  uint8_t op_extra[MAX_SYMS * 2];
  uint8_t op_sym2[MAX_SYMS * 2]; /* op 19's following delta symbol */
  uint32_t freq[PRE_SYMS];
  uint8_t plen[PRE_SYMS];
  uint32_t pcode[PRE_SYMS];
  int nops = 0, x = first, i;
  memset(freq, 0, sizeof(freq));
  while (x < last) {
    int r;
    if (nw[x] == 0) {
      r = 1;
      while (x + r < last && nw[x + r] == 0) ++r;
      if (r >= 20) {
        const int k = r < 51 ? r : 51;
        ops[nops] = 18;
        op_extra[nops++] = (uint8_t)(k - 20);
        ++freq[18];
        x += k;
        continue;
      }
      if (r >= 4) {
        const int k = r < 19 ? r : 19;
        ops[nops] = 17;
        op_extra[nops++] = (uint8_t)(k - 4);
        ++freq[17];
        x += k;
        continue;
      }
    }
    r = 1;
    while (x + r < last && nw[x + r] == nw[x]) ++r;
    if (r >= 4) {
      const int k = r < 5 ? r : 5;
      const int z = ((int)prev[x] - (int)nw[x] + 17) % 17;
      ops[nops] = 19;
      op_extra[nops] = (uint8_t)(k - 4);
      op_sym2[nops++] = (uint8_t)z;
      ++freq[19];
      ++freq[z];
      x += k;
      continue;
    }
    {
      const int z = ((int)prev[x] - (int)nw[x] + 17) % 17;
      ops[nops++] = (uint8_t)z;
      ++freq[z];
      x += 1;
    }
  }
  huffman_lengths(freq, PRE_SYMS, 15, plen);
  canonical_codes(plen, PRE_SYMS, pcode);
  for (i = 0; i < PRE_SYMS; ++i) put_bits(e, plen[i], 4);
  for (i = 0; i < nops; ++i) {
    const int o = ops[i];
    put_bits(e, pcode[o], plen[o]);
    if (o == 17)
      put_bits(e, op_extra[i], 4);
    else if (o == 18)
      put_bits(e, op_extra[i], 5);
    else if (o == 19) {
      put_bits(e, op_extra[i], 1);
      put_bits(e, pcode[op_sym2[i]], plen[op_sym2[i]]);
    }
  }
}

/* One frame [start, end) as one verbatim block; the payload is appended to e->out. */
static void encode_frame(Enc* e, uint32_t start, uint32_t end, int first) {
  uint32_t mfreq[MAIN_SYMS], lfreq[LEN_SYMS];
  uint8_t mlen[MAIN_SYMS], llen[LEN_SYMS];
  uint32_t mcode[MAIN_SYMS], lcode[LEN_SYMS];
  const uint32_t size = end - start;
  uint32_t i;
  tokenize(e, start, end);
  memset(mfreq, 0, sizeof(mfreq));
  memset(lfreq, 0, sizeof(lfreq));
  for (i = 0; i < e->ntok; ++i) {
    ++mfreq[e->tok[i].main_sym];
    if (e->tok[i].len_sym >= 0) ++lfreq[e->tok[i].len_sym];
  }
  huffman_lengths(mfreq, MAIN_SYMS, 16, mlen);
  huffman_lengths(lfreq, LEN_SYMS, 16, llen);
  canonical_codes(mlen, MAIN_SYMS, mcode);
  canonical_codes(llen, LEN_SYMS, lcode);
  e->acc = 0;
  e->nbits = 0;
  if (first) put_bits(e, 0, 1); /* no Intel E8 translation */
  put_bits(e, 1, 3);           /* verbatim block */
  put_bits(e, size >> 8, 16);
  put_bits(e, size & 0xFFu, 8);
  write_lengths(e, mlen, e->main_prev, 0, 256);
  write_lengths(e, mlen, e->main_prev, 256, MAIN_SYMS);
  write_lengths(e, llen, e->len_prev, 0, LEN_SYMS);
  memcpy(e->main_prev, mlen, sizeof(mlen));
  memcpy(e->len_prev, llen, sizeof(llen));
  for (i = 0; i < e->ntok; ++i) {
    const Token* t = &e->tok[i];
    put_bits(e, mcode[t->main_sym], mlen[t->main_sym]);
    if (t->len_sym >= 0) put_bits(e, lcode[t->len_sym], llen[t->len_sym]);
    if (t->extra_n) put_bits(e, t->extra, t->extra_n);
  }
  flush_bits(e);
}

FM4LZXENC_API int fm4lzxenc_version(void) { return FM4LZXENC_VERSION; }

/* Room enough for any output of fm4lzx_compress on n bytes (its result is only used when smaller than n). */
FM4LZXENC_API size_t fm4lzx_compress_bound(size_t n) { return n + n / 2 + 4096; }

/* Compresses src[0..n) (1 <= n < 0x7F000000, about 2 GB) into out (out_cap bytes) as one XMemCompress LZX stream in FM4's
 * framing; chain = the hash-chain steps per search, nice = the match length that ends a search. Returns 0 and
 * the size in *out_size; 1 when the stream does not fit in out_cap or a chunk would not fit its 16-bit size
 * field (store the entry instead); -1 on bad arguments or no memory, with a message in err. */
FM4LZXENC_API int fm4lzx_compress(const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size,
                                  int chain, int nice, char* err, size_t err_size) {
  Enc* e;
  uint8_t* chunk;
  uint32_t start, total = 0;
  int rc = 0;
  if (err && err_size) err[0] = 0;
  /* The frame loop's 32-bit position and the 32-bit output size (at most about twice n) both stay in range below
   * 0x7F000000; nearer 4 GB the position wrapped and the loop never ended. */
  if (!src || !out || !out_size || n == 0 || n >= 0x7F000000u || chain < 1 || nice < 3) {
    if (err && err_size) snprintf(err, err_size, "bad arguments");
    return -1;
  }
  e = (Enc*)malloc(sizeof(Enc));
  chunk = (uint8_t*)malloc(CHUNK_CAP);
  if (!e || !chunk) {
    free(e);
    free(chunk);
    if (err && err_size) snprintf(err, err_size, "out of memory");
    return -1;
  }
  memset(e->head, 0xFF, sizeof(e->head));
  e->src = src;
  e->n = (uint32_t)n;
  e->inserted = 0;
  e->r[0] = e->r[1] = e->r[2] = 1;
  e->chain = chain;
  e->nice = nice > (int)MAX_MATCH ? (int)MAX_MATCH : nice;
  memset(e->main_prev, 0, sizeof(e->main_prev));
  memset(e->len_prev, 0, sizeof(e->len_prev));
  init_position_tables(e);
  for (start = 0; start < e->n; start += FRAME) {
    const uint32_t end = e->n - start > FRAME ? start + FRAME : e->n;
    const int last = end == e->n;
    uint32_t cs, hdr;
    e->out = chunk;
    e->out_len = 0;
    e->out_cap = CHUNK_CAP;
    e->overflow = 0;
    encode_frame(e, start, end, start == 0);
    cs = e->out_len;
    if (e->overflow || cs == 0 || cs >= (last ? 0x10000u : 0xFF00u)) {
      rc = 1;
      break;
    }
    hdr = last ? 5u : 2u;
    if ((size_t)total + hdr + cs + (last ? 5u : 0u) > out_cap) {
      rc = 1;
      break;
    }
    if (last) {
      const uint32_t fs = end - start;
      out[total++] = 0xFF;
      out[total++] = (uint8_t)(fs >> 8);
      out[total++] = (uint8_t)fs;
    }
    out[total++] = (uint8_t)(cs >> 8);
    out[total++] = (uint8_t)cs;
    memcpy(out + total, chunk, cs);
    total += cs;
    if (last) {
      memset(out + total, 0, 5);
      total += 5;
    }
  }
  free(chunk);
  free(e);
  *out_size = rc == 0 ? total : 0;
  return rc;
}
