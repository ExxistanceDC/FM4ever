/* fm4carfiles: an FM4 car's own model files read straight out of the player's FM4 files, for the ported
 * cars whose dents are FM4's own words (hzcar.py --dents sibling): the car's zip on FM4's disc 1, else the FM4 content
 * package that carries it, found through the package index (scripts\data\fm4packs.py's fm4packs.json): an STFS package
 * of disc 2 or the downloads read in place, or Setup's content store. scripts\data\dentsynth.py sibling_models_py is the
 * reference, proven against this byte for byte (car_native.py selftest; every port through).
 *
 * The readers follow scripts\data\stfs.py (the file table with its name checks and both table layouts, the hash chain),
 * Python's zipfile directory reading as fzip.FZip uses it (end record, ZIP64, the offset of prepended data) and
 * fzip.FZip.read (stored or LZX entries, the size and CRC-32 checked). Plain C99 apart from opening a UTF-8 path on
 * Windows and 64-bit seeks. */
#if !defined(_WIN32)
#define _FILE_OFFSET_BITS 64
#else
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#define FM4CARFILES_API __declspec(dllexport)
#else
#include <sys/stat.h>
#include <sys/types.h>
#define FM4CARFILES_API __attribute__((visibility("default")))
#endif

int fm4lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* out, size_t out_size, int window_bits,
                      int32_t* stats, char* err, size_t err_size);

/* ---------------------------------------------------------------------------------------------------------------
 * files */

static FILE* open_utf8(const char* path) {
#if defined(_WIN32)
  wchar_t w[2048];
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, 2048) <= 0) return NULL;
  return _wfopen(w, L"rb");
#else
  return fopen(path, "rb");
#endif
}

static int is_file(const char* path) {
#if defined(_WIN32)
  wchar_t w[2048];
  DWORD a;
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, 2048) <= 0) return 0;
  a = GetFileAttributesW(w);
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static int64_t file_size(FILE* f) {
#if defined(_WIN32)
  if (_fseeki64(f, 0, SEEK_END)) return -1;
  return _ftelli64(f);
#else
  if (fseeko(f, 0, SEEK_END)) return -1;
  return (int64_t)ftello(f);
#endif
}

/* bytes read at off (short at the end of the file) */
static int64_t read_at(FILE* f, int64_t off, uint8_t* buf, int64_t n) {
  if (off < 0) return 0;
#if defined(_WIN32)
  if (_fseeki64(f, off, SEEK_SET)) return 0;
#else
  if (fseeko(f, (off_t)off, SEEK_SET)) return 0;
#endif
  return (int64_t)fread(buf, 1, (size_t)n, f);
}

static uint32_t le16(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return le16(p) | ((uint32_t)le16(p + 2) << 16); }
static uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }
static uint32_t be16x(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be32x(const uint8_t* p) { return (be16x(p) << 16) | be16x(p + 2); }
static uint32_t u24le(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16); }
static uint32_t u24be(const uint8_t* p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }

static void set_err(char* err, int64_t cap, const char* a, const char* b) {
  if (!err || cap <= 0) return;
  snprintf(err, (size_t)cap, "%s%s", a, b ? b : "");
}

/* ---------------------------------------------------------------------------------------------------------------
 * STFS (stfs.py) */

#define ST_BLOCK 0x1000
static const int64_t PER_LEVEL[3] = {170, 170 * 170, 170 * 170 * 170};

typedef struct {
  char name[64];
  int dir, consecutive;
  uint32_t start, size;
  uint32_t parent;
} st_ent;

typedef struct {
  FILE* f;
  int64_t data_start;
  int tables;
  uint32_t vd_flags, total_blocks, ft_block_count, ft_block;
  st_ent* e;
  int64_t n, cap;
} stfs;

static int64_t st_backing(const stfs* s, int64_t idx) {
  int64_t block = idx;
  int k;
  for (k = 0; k < 3; k++) {
    int64_t base = PER_LEVEL[k];
    block += ((idx + base) / base) * s->tables;
    if (idx < base) break;
  }
  return block;
}

static int64_t st_read_block(const stfs* s, int64_t idx, uint8_t* buf) {
  return read_at(s->f, s->data_start + st_backing(s, idx) * ST_BLOCK, buf, ST_BLOCK);
}

static int64_t st_table_block(const stfs* s, int64_t idx, int level) {
  if (level == 0) return st_backing(s, (idx / 170) * 170) - s->tables;
  if (level == 1) {
    int64_t first = (idx / PER_LEVEL[1]) * PER_LEVEL[1];
    if (first == 0) return 170 + s->tables;
    return st_backing(s, first) - 2 * s->tables;
  }
  return 170 * (170 + s->tables) + s->tables;
}

/* the hash entry's next block of data block idx; -1: cut short */
static int64_t st_next(const stfs* s, int64_t idx) {
  uint8_t e[0x18];
  int copy = 0;
  if (s->tables == 2) {
    int level, top = s->total_blocks <= PER_LEVEL[0] ? 0 : s->total_blocks <= PER_LEVEL[1] ? 1 : 2;
    copy = (s->vd_flags >> 1) & 1;
    for (level = top; level > 0; level--) {
      int64_t entry = (idx / PER_LEVEL[level - 1]) % 170;
      if (read_at(s->f, s->data_start + (st_table_block(s, idx, level) + copy) * ST_BLOCK + entry * 0x18, e, 0x18) !=
          0x18)
        return -1;
      copy = (e[0x14] >> 6) & 1;
    }
  }
  if (read_at(s->f, s->data_start + (st_table_block(s, idx, 0) + copy) * ST_BLOCK + (idx % 170) * 0x18, e, 0x18) !=
      0x18)
    return -1;
  return u24be(e + 0x15);
}

/* stfs.name_problem: 0 when the name can be a file name */
static int st_name_problem(const char* name) {
  size_t n = strlen(name), i;
  char base[64];
  size_t b = 0;
  if (!n) return 1;
  if (!strcmp(name, ".") || !strcmp(name, "..")) return 1;
  for (i = 0; i < n; i++)
    if (name[i] == '/' || name[i] == '\\' || name[i] == ':' || (unsigned char)name[i] < 0x20 ||
        (unsigned char)name[i] == 0x7F)
      return 1;
  if (name[n - 1] == '.' || name[n - 1] == ' ') return 1;
  while (b < n && name[b] != '.') b++;
  memcpy(base, name, b);
  base[b] = 0;
  while (b && base[b - 1] == ' ') base[--b] = 0;
  for (i = 0; i < b; i++)
    if (base[i] >= 'A' && base[i] <= 'Z') base[i] = (char)(base[i] - 'A' + 'a');
  {
    static const char* dev[] = {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"};
    for (i = 0; i < sizeof(dev) / sizeof(dev[0]); i++)
      if (!strcmp(base, dev[i])) return 1;
  }
  if (b == 4 && (!strncmp(base, "com", 3) || !strncmp(base, "lpt", 3)) && base[3] >= '0' && base[3] <= '9') return 1;
  return 0;
}

/* 0 parsed, 1 a value error (try the other table layout), 2 refused (a name or a folder loop) */
static int st_file_table(stfs* s) {
  uint8_t blk[ST_BLOCK];
  int64_t idx = s->ft_block, k, i;
  s->n = 0;
  for (k = 0; k < (int64_t)s->ft_block_count; k++) {
    int64_t nxt;
    if (idx >= (int64_t)s->total_blocks) return 1;
    if (st_read_block(s, idx, blk) != ST_BLOCK) return 1;
    for (i = 0; i < ST_BLOCK; i += 0x40) {
      const uint8_t* e = blk + i;
      int flags = e[0x28], nl = flags & 0x3F, c;
      st_ent* t;
      if (!nl) continue;
      for (c = 0; c < nl; c++)
        if (e[c] < 0x20 || e[c] >= 0x7F) return 1;
      if (s->n == s->cap) {
        int64_t nc = s->cap ? 2 * s->cap : 256;
        st_ent* ne = (st_ent*)realloc(s->e, sizeof(st_ent) * (size_t)nc);
        if (!ne) return 1;
        s->e = ne;
        s->cap = nc;
      }
      t = s->e + s->n;
      memcpy(t->name, e, (size_t)nl);
      t->name[nl] = 0;
      if (st_name_problem(t->name)) return 2;
      t->dir = (flags & 0x80) != 0;
      t->consecutive = (flags & 0x40) != 0;
      t->start = u24le(e + 0x2F);
      t->parent = be16x(e + 0x32);
      t->size = be32x(e + 0x34);
      if (!t->dir && t->size && t->start >= s->total_blocks) return 1;
      s->n++;
    }
    if (s->n == 0) return 1;
    nxt = st_next(s, idx);
    if (nxt < 0) return 1;
    idx = nxt == 0xFFFFFF ? idx + 1 : nxt;
  }
  { /* every chain of parents ends at the root */
    uint8_t* state = (uint8_t*)calloc((size_t)(s->n ? s->n : 1), 1);
    int64_t* chain = (int64_t*)malloc(sizeof(int64_t) * (size_t)(s->n ? s->n : 1));
    int rc = 0;
    if (!state || !chain) {
      free(state);
      free(chain);
      return 1;
    }
    for (i = 0; i < s->n && !rc; i++) {
      int64_t m = 0, at = i;
      while (at != 0xFFFF) {
        if (at >= s->n) {
          rc = 2;
          break;
        }
        if (state[at] == 2) break;
        if (state[at] == 1) {
          rc = 2;
          break;
        }
        state[at] = 1;
        chain[m++] = at;
        at = s->e[at].parent;
      }
      for (k = 0; k < m; k++) state[chain[k]] = 2;
    }
    free(state);
    free(chain);
    return rc;
  }
}

static void st_close(stfs* s) {
  if (s->f) fclose(s->f);
  free(s->e);
  memset(s, 0, sizeof(*s));
}

static int st_open(stfs* s, const char* path, char* err, int64_t cap) {
  uint8_t h[0xA000];
  int64_t got;
  int pref, t, rc = 1, refused = 0;
  memset(s, 0, sizeof(*s));
  s->f = open_utf8(path);
  if (!s->f) {
    set_err(err, cap, "cannot open ", path);
    return -1;
  }
  memset(h, 0, sizeof(h));
  got = read_at(s->f, 0, h, sizeof(h));
  if (got < 0x1711 || !(memcmp(h, "CON ", 4) == 0 || memcmp(h, "LIVE", 4) == 0 || memcmp(h, "PIRS", 4) == 0)) {
    set_err(err, cap, "not an STFS package: ", path);
    st_close(s);
    return -1;
  }
  {
    uint32_t header_size = be32x(h + 0x340);
    int vd = 0x379;
    s->vd_flags = h[vd + 2];
    s->ft_block_count = le16(h + vd + 3);
    s->ft_block = u24le(h + vd + 5);
    s->total_blocks = be32x(h + vd + 0x1C);
    s->data_start = ((int64_t)header_size + ST_BLOCK - 1) & ~(int64_t)(ST_BLOCK - 1);
    if (be32x(h + 0x3A9) != 0) {
      set_err(err, cap, "an SVOD package: ", path);
      st_close(s);
      return -1;
    }
  }
  pref = (s->vd_flags & 1) ? 1 : 2;
  for (t = 0; t < 2; t++) {
    s->tables = t ? 3 - pref : pref;
    rc = st_file_table(s);
    if (rc == 0) break;
    if (rc == 2) refused = 1;
  }
  if (rc) {
    set_err(err, cap, refused ? "a file table no reader may follow: " : "could not parse the file table: ", path);
    st_close(s);
    return -1;
  }
  return 0;
}

/* entry i's path (stfs.path_of) into out */
static void st_path(const stfs* s, int64_t i, char* out, size_t cap) {
  int64_t parts[256], m = 0, k;
  size_t o = 0;
  while (i != 0xFFFF && m < 256) {
    parts[m++] = i;
    i = s->e[i].parent;
  }
  out[0] = 0;
  for (k = m - 1; k >= 0; k--) {
    size_t l = strlen(s->e[parts[k]].name);
    if (o + l + 2 >= cap) break;
    if (k != m - 1) out[o++] = '/';
    memcpy(out + o, s->e[parts[k]].name, l);
    o += l;
    out[o] = 0;
  }
}

/* ---------------------------------------------------------------------------------------------------------------
 * a byte source: a plain file, or an STFS entry (stfs.EntryReader) */

typedef struct {
  FILE* f;
  const stfs* s;    /* NULL: plain file */
  int64_t size;
  int64_t* blocks;  /* data block of each 4 KB of the entry */
} source;

/* 0, or -1 when the hash chain is cut short */
static int src_entry(source* r, const stfs* s, const st_ent* e) {
  int64_t n = ((int64_t)e->size + ST_BLOCK - 1) / ST_BLOCK, k, idx = e->start;
  memset(r, 0, sizeof(*r));
  r->s = s;
  r->f = s->f;
  r->size = e->size;
  r->blocks = (int64_t*)malloc(sizeof(int64_t) * (size_t)(n ? n : 1));
  if (!r->blocks) return -1;
  for (k = 0; k < n; k++) {
    r->blocks[k] = e->consecutive ? (int64_t)e->start + k : idx;
    if (!e->consecutive && k + 1 < n) {
      idx = st_next(s, idx);
      if (idx < 0) return -1;
    }
  }
  return 0;
}

/* bytes read at off, at most n (short only at the end; -1 when a block is past the package's end) */
static int64_t src_read(const source* r, int64_t off, uint8_t* buf, int64_t n) {
  int64_t got = 0;
  if (off < 0 || off >= r->size) return 0;
  if (n > r->size - off) n = r->size - off;
  if (!r->s) return read_at(r->f, off, buf, n);
  while (got < n) {
    int64_t k = (off + got) / ST_BLOCK, o = (off + got) % ST_BLOCK, take = ST_BLOCK - o, have;
    uint8_t blk[ST_BLOCK];
    if (take > n - got) take = n - got;
    have = st_read_block(r->s, r->blocks[k], blk);
    if (have <= o) return -1;
    if (have < o + take) return -1;
    memcpy(buf + got, blk + o, (size_t)take);
    got += take;
  }
  return got;
}

/* ---------------------------------------------------------------------------------------------------------------
 * zip (zipfile's directory reading, fzip.FZip.read) */

static uint32_t crc_table[256];
static int crc_ready = 0;

static uint32_t crc32_of(const uint8_t* p, int64_t n) {
  uint32_t c = 0xFFFFFFFFu;
  int64_t i;
  if (!crc_ready) {
    uint32_t k, j, v;
    for (k = 0; k < 256; k++) {
      v = k;
      for (j = 0; j < 8; j++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
      crc_table[k] = v;
    }
    crc_ready = 1;
  }
  for (i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

typedef struct {
  int64_t start_dir, size_cd, concat;
} zip_dir;

/* zipfile._EndRecData / _EndRecData64 / _RealGetContents's start of the directory. 0 or -1. */
static int zip_find_dir(const source* r, zip_dir* d, char* err, int64_t cap) {
  int64_t fs = r->size, at = -1, loc, size_cd, offset_cd, concat;
  uint8_t tail[22], *buf = NULL;
  int zip64 = 0;
  uint8_t rec[22];
  if (fs >= 22 && src_read(r, fs - 22, tail, 22) == 22 && !memcmp(tail, "PK\005\006", 4) && tail[20] == 0 &&
      tail[21] == 0) {
    at = fs - 22;
    memcpy(rec, tail, 22);
  } else {
    int64_t mcs = fs - 65535 - 22 > 0 ? fs - 65535 - 22 : 0, n = fs - mcs, k;
    buf = (uint8_t*)malloc((size_t)(n ? n : 1));
    if (!buf || src_read(r, mcs, buf, n) != n) {
      free(buf);
      set_err(err, cap, "a zip that does not read", NULL);
      return -1;
    }
    for (k = n - 4; k >= 0; k--)
      if (!memcmp(buf + k, "PK\005\006", 4)) break;
    if (k < 0 || n - k < 22) {
      free(buf);
      set_err(err, cap, "not a zip file", NULL);
      return -1;
    }
    memcpy(rec, buf + k, 22);
    at = mcs + k;
    free(buf);
  }
  size_cd = le32(rec + 12);
  offset_cd = le32(rec + 16);
  loc = at;
  { /* _EndRecData64: the ZIP64 locator 20 bytes before the end record */
    uint8_t l[20], e64[56];
    if (at - 20 >= 0 && src_read(r, at - 20, l, 20) == 20 && !memcmp(l, "PK\006\007", 4)) {
      if (le32(l + 4) != 0 || le32(l + 16) > 1) {
        set_err(err, cap, "a zip spanning several disks", NULL);
        return -1;
      }
      if (at - 76 >= 0 && src_read(r, at - 76, e64, 56) == 56 && !memcmp(e64, "PK\006\006", 4)) {
        zip64 = 1;
        size_cd = (int64_t)le64(e64 + 40);
        offset_cd = (int64_t)le64(e64 + 48);
      }
    }
  }
  concat = loc - size_cd - offset_cd;
  if (zip64) concat -= 56 + 20;
  d->concat = concat;
  d->start_dir = offset_cd + concat;
  d->size_cd = size_cd;
  if (d->start_dir < 0) {
    set_err(err, cap, "a bad zip directory offset", NULL);
    return -1;
  }
  return 0;
}

/* The entries named prefix + want[k] (lower-case, '\\' read as '/'), each the first such entry of the directory, read
 * and checked as fzip.FZip.read with stored or LZX entries only. got[k] = 1 when found. 0, or -1 (err). */
static int zip_read_named(const source* r, const char* prefix, const char* const* want, int nwant, uint8_t** out,
                          int64_t* out_len, int* got, char* err, int64_t cap) {
  zip_dir d;
  uint8_t* cd;
  int64_t pos = 0;
  int k;
  for (k = 0; k < nwant; k++) got[k] = 0;
  if (zip_find_dir(r, &d, err, cap)) return -1;
  cd = (uint8_t*)malloc((size_t)(d.size_cd ? d.size_cd : 1));
  if (!cd) return -1;
  if (src_read(r, d.start_dir, cd, d.size_cd) != d.size_cd) {
    free(cd);
    set_err(err, cap, "a zip directory that does not read", NULL);
    return -1;
  }
  while (pos < d.size_cd) {
    const uint8_t* c = cd + pos;
    uint32_t nlen, xlen, clen, method, crc;
    int64_t csize, usize, hoff;
    char name[1024];
    size_t i;
    if (pos + 46 > d.size_cd || memcmp(c, "PK\001\002", 4)) {
      free(cd);
      set_err(err, cap, "a bad zip directory entry", NULL);
      return -1;
    }
    method = le16(c + 10);
    crc = le32(c + 16);
    csize = le32(c + 20);
    usize = le32(c + 24);
    nlen = le16(c + 28);
    xlen = le16(c + 30);
    clen = le16(c + 32);
    hoff = le32(c + 42);
    if (pos + 46 + nlen + xlen + clen > d.size_cd) {
      free(cd);
      set_err(err, cap, "a bad zip directory entry", NULL);
      return -1;
    }
    { /* ZIP64 extra field (zipfile._decodeExtra) */
      const uint8_t* x = c + 46 + nlen;
      uint32_t xo = 0;
      while (xo + 4 <= xlen) {
        uint32_t tp = le16(x + xo), ln = le16(x + xo + 2);
        if (xo + 4 + ln > xlen) break;
        if (tp == 1) {
          const uint8_t* v = x + xo + 4;
          uint32_t vo = 0;
          if (usize == 0xFFFFFFFF && vo + 8 <= ln) usize = (int64_t)le64(v + vo), vo += 8;
          if (csize == 0xFFFFFFFF && vo + 8 <= ln) csize = (int64_t)le64(v + vo), vo += 8;
          if (hoff == 0xFFFFFFFF && vo + 8 <= ln) hoff = (int64_t)le64(v + vo), vo += 8;
        }
        xo += 4 + ln;
      }
    }
    for (i = 0; i < nlen && i < sizeof(name) - 1; i++) {
      char ch = (char)c[46 + i];
      if (ch == '\\') ch = '/';
      if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
      name[i] = ch;
    }
    name[i] = 0;
    pos += 46 + nlen + xlen + clen;
    if (nlen && name[nlen - 1] == '/') continue;
    {
      size_t pl = strlen(prefix);
      if (strncmp(name, prefix, pl)) continue;
      for (k = 0; k < nwant; k++)
        if (!got[k] && !strcmp(name + pl, want[k])) break;
      if (k == nwant) continue;
    }
    { /* fzip.FZip.raw + read */
      uint8_t lh[30], *raw, *data;
      hoff += d.concat;
      if (src_read(r, hoff, lh, 30) != 30 || memcmp(lh, "PK\003\004", 4)) {
        free(cd);
        set_err(err, cap, "a bad local header: ", name);
        return -1;
      }
      if (method != 0 && method != 21) {
        free(cd);
        set_err(err, cap, "an entry neither stored nor LZX: ", name);
        return -1;
      }
      raw = (uint8_t*)malloc((size_t)(csize ? csize : 1));
      if (!raw || src_read(r, hoff + 30 + le16(lh + 26) + le16(lh + 28), raw, csize) != csize) {
        free(raw);
        free(cd);
        set_err(err, cap, "an entry cut short: ", name);
        return -1;
      }
      if (method == 21) {
        char lerr[200];
        data = (uint8_t*)malloc((size_t)(usize ? usize : 1));
        if (!data || fm4lzx_decompress(raw, (size_t)csize, data, (size_t)usize, 17, NULL, lerr, sizeof(lerr))) {
          free(data);
          free(raw);
          free(cd);
          set_err(err, cap, "an LZX entry that does not decode: ", name);
          return -1;
        }
        free(raw);
      } else {
        if (csize != usize) {
          free(raw);
          free(cd);
          set_err(err, cap, "a stored entry of the wrong size: ", name);
          return -1;
        }
        data = raw;
      }
      if (crc32_of(data, usize) != crc) {
        free(data);
        free(cd);
        set_err(err, cap, "a CRC-32 mismatch: ", name);
        return -1;
      }
      out[k] = data;
      out_len[k] = usize;
      got[k] = 1;
    }
  }
  free(cd);
  return 0;
}

/* ---------------------------------------------------------------------------------------------------------------
 * the package index (fm4packs.json): a small JSON reader */

typedef struct {
  const char* p;
  const char* end;
  int bad;
} jr;

static void j_ws(jr* j) {
  while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static int j_hex(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* a string at p (after the quote is checked); its UTF-8 into out (cap) when out is set */
static int j_string(jr* j, char* out, size_t cap) {
  size_t o = 0;
  if (j->p >= j->end || *j->p != '"') return j->bad = 1, 0;
  j->p++;
  while (j->p < j->end && *j->p != '"') {
    unsigned cp;
    if ((unsigned char)*j->p < 0x20) return j->bad = 1, 0;
    if (*j->p == '\\') {
      j->p++;
      if (j->p >= j->end) return j->bad = 1, 0;
      switch (*j->p) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = 8; break;
        case 'f': cp = 12; break;
        case 'n': cp = 10; break;
        case 'r': cp = 13; break;
        case 't': cp = 9; break;
        case 'u': {
          int k, h;
          cp = 0;
          for (k = 1; k <= 4; k++) {
            if (j->p + k >= j->end || (h = j_hex(j->p[k])) < 0) return j->bad = 1, 0;
            cp = cp * 16 + (unsigned)h;
          }
          j->p += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && j->p + 6 < j->end && j->p[1] == '\\' && j->p[2] == 'u') {
            unsigned lo = 0;
            int ok = 1;
            for (k = 3; k <= 6; k++) {
              if ((h = j_hex(j->p[k])) < 0) ok = 0;
              else lo = lo * 16 + (unsigned)h;
            }
            if (ok && lo >= 0xDC00 && lo < 0xE000) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              j->p += 6;
            }
          }
          break;
        }
        default: return j->bad = 1, 0;
      }
      j->p++;
    } else {
      cp = (unsigned char)*j->p++;
      if (out && o + 1 < cap) out[o++] = (char)cp;
      continue;
    }
    if (out) { /* the escape as UTF-8 */
      char t[4];
      int m = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4, k;
      if (m == 1) t[0] = (char)cp;
      else if (m == 2) t[0] = (char)(0xC0 | (cp >> 6)), t[1] = (char)(0x80 | (cp & 0x3F));
      else if (m == 3) t[0] = (char)(0xE0 | (cp >> 12)), t[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), t[2] = (char)(0x80 | (cp & 0x3F));
      else t[0] = (char)(0xF0 | (cp >> 18)), t[1] = (char)(0x80 | ((cp >> 12) & 0x3F)),
           t[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), t[3] = (char)(0x80 | (cp & 0x3F));
      for (k = 0; k < m; k++)
        if (o + 1 < cap) out[o++] = t[k];
    }
  }
  if (j->p >= j->end) return j->bad = 1, 0;
  j->p++;
  if (out && cap) out[o] = 0;
  return 1;
}

static void j_skip(jr* j, int depth);

static void j_skip_number(jr* j) {
  const char* s = j->p;
  if (j->p < j->end && *j->p == '-') j->p++;
  while (j->p < j->end && ((*j->p >= '0' && *j->p <= '9') || *j->p == '.' || *j->p == 'e' || *j->p == 'E' ||
                           *j->p == '+' || *j->p == '-'))
    j->p++;
  if (j->p == s) j->bad = 1;
}

static void j_skip(jr* j, int depth) {
  j_ws(j);
  if (depth > 64 || j->p >= j->end) {
    j->bad = 1;
    return;
  }
  if (*j->p == '"') {
    j_string(j, NULL, 0);
  } else if (*j->p == '{' || *j->p == '[') {
    char close = *j->p == '{' ? '}' : ']';
    int obj = *j->p == '{';
    j->p++;
    j_ws(j);
    if (j->p < j->end && *j->p == close) {
      j->p++;
      return;
    }
    while (!j->bad) {
      if (obj) {
        j_ws(j);
        j_string(j, NULL, 0);
        j_ws(j);
        if (j->p >= j->end || *j->p != ':') {
          j->bad = 1;
          return;
        }
        j->p++;
      }
      j_skip(j, depth + 1);
      j_ws(j);
      if (j->p < j->end && *j->p == ',') {
        j->p++;
        continue;
      }
      if (j->p < j->end && *j->p == close) {
        j->p++;
        return;
      }
      j->bad = 1;
    }
  } else if (!strncmp(j->p, "true", 4) && j->end - j->p >= 4) {
    j->p += 4;
  } else if (!strncmp(j->p, "false", 5) && j->end - j->p >= 5) {
    j->p += 5;
  } else if (!strncmp(j->p, "null", 4) && j->end - j->p >= 4) {
    j->p += 4;
  } else {
    j_skip_number(j);
  }
}

/* In the object at j->p: the position of the last member named key (NULL when none); j->p after the object. */
static const char* j_member(jr* j, const char* key) {
  const char* found = NULL;
  char name[256];
  j_ws(j);
  if (j->p >= j->end || *j->p != '{') {
    j->bad = 1;
    return NULL;
  }
  j->p++;
  j_ws(j);
  if (j->p < j->end && *j->p == '}') {
    j->p++;
    return NULL;
  }
  while (!j->bad) {
    j_ws(j);
    if (!j_string(j, name, sizeof(name))) return NULL;
    j_ws(j);
    if (j->p >= j->end || *j->p != ':') {
      j->bad = 1;
      return NULL;
    }
    j->p++;
    j_ws(j);
    if (!strcmp(name, key)) found = j->p;
    j_skip(j, 1);
    j_ws(j);
    if (j->p < j->end && *j->p == ',') {
      j->p++;
      continue;
    }
    if (j->p < j->end && *j->p == '}') {
      j->p++;
      return found;
    }
    j->bad = 1;
  }
  return NULL;
}

/* fm4packs.load()[low]: 1 found (package, zip, display: the display empty when none), 0 not there, -1 unreadable */
static int index_lookup(const char* path, const char* low, char* package, char* zip, char* display, size_t cap) {
  FILE* f = open_utf8(path);
  int64_t n;
  char* text;
  jr j;
  const char *cars, *rec, *v;
  if (!f) return 0; /* fm4packs.load: no index, no cars */
  n = file_size(f);
  if (n < 0) {
    fclose(f);
    return -1;
  }
  text = (char*)malloc((size_t)(n ? n : 1));
  if (!text || read_at(f, 0, (uint8_t*)text, n) != n) {
    free(text);
    fclose(f);
    return -1;
  }
  fclose(f);
  j.p = text;
  j.end = text + n;
  j.bad = 0;
  if (n >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
    j.bad = 1; /* json.loads refuses a BOM in a str */
  cars = j.bad ? NULL : j_member(&j, "cars");
  j_ws(&j);
  if (j.bad || j.p != j.end) {
    free(text);
    return -1;
  }
  if (!cars) {
    free(text);
    return 0;
  }
  j.p = cars;
  if (*cars != '{') { /* .get("cars", {}) is not a dict: .get(low) fails */
    free(text);
    return -1;
  }
  rec = j_member(&j, low);
  if (j.bad || !rec) {
    free(text);
    return j.bad ? -1 : 0;
  }
  if (!strncmp(rec, "null", 4)) { /* .get(low) is None: not there */
    free(text);
    return 0;
  }
  if (*rec != '{') {
    free(text);
    return -1;
  }
  package[0] = zip[0] = display[0] = 0;
  j.p = rec;
  v = j_member(&j, "package");
  if (!v || *v != '"') {
    free(text);
    return -1;
  }
  j.p = v;
  j_string(&j, package, cap);
  j.p = rec;
  v = j_member(&j, "zip");
  if (!v || *v != '"') {
    free(text);
    return -1;
  }
  j.p = v;
  j_string(&j, zip, cap);
  j.p = rec;
  v = j_member(&j, "display");
  if (v && *v == '"') {
    j.p = v;
    j_string(&j, display, cap);
  } else {
    strncpy(display, package, cap - 1); /* rec.get("display", rec.get("package")) */
    display[cap - 1] = 0;
  }
  free(text);
  return j.bad ? -1 : 1;
}

/* ---------------------------------------------------------------------------------------------------------------
 * the car's three body models */

FM4CARFILES_API int fm4carfiles_version(void) { return 1; }

FM4CARFILES_API void fm4carfiles_free(void* p) { free(p); }

static void join(char* out, size_t cap, const char* a, const char* b) {
  size_t l = strlen(a);
  snprintf(out, cap, "%s%s%s", a, (l && (a[l - 1] == '/' || a[l - 1] == '\\')) ? "" : "/", b);
}

/* FM4 car `media`'s <low>_lod0.carbin, <low>.carbin and <low>_cockpit.carbin (out[0..2], malloc'd: free with
 * fm4carfiles_free) from FM4's disc zip `disc_zip`, else the package fm4packs.json (`index`) names: the STFS file
 * <disc2>/<package> or <downloads>/<package>, else <store>/<package>/<zip> (store empty: none). where: "disc", or the
 * index's display name. Returns 1 disc, 2 an STFS package, 3 the store; 0 not among the player's files, -1 there but
 * unreadable or lacking a model (why in err). */
FM4CARFILES_API int64_t fm4carfiles_sibling_models(const char* media, const char* disc_zip, const char* index,
                                                    const char* disc2, const char* downloads, const char* store,
                                                    uint8_t** out, int64_t* out_len, char* where, int64_t where_cap,
                                                    char* err, int64_t err_cap) {
  char low[256], want0[300], want1[300], want2[300], prefix[300], path[4096];
  const char* want[3];
  int got[3] = {0, 0, 0}, k, rc;
  size_t i;
  source r;
  stfs s;
  int64_t status;
  for (i = 0; media[i] && i < sizeof(low) - 1; i++)
    low[i] = (media[i] >= 'A' && media[i] <= 'Z') ? (char)(media[i] - 'A' + 'a') : media[i];
  low[i] = 0;
  snprintf(want0, sizeof(want0), "%s_lod0.carbin", low);
  snprintf(want1, sizeof(want1), "%s.carbin", low);
  snprintf(want2, sizeof(want2), "%s_cockpit.carbin", low);
  want[0] = want0;
  want[1] = want1;
  want[2] = want2;
  for (k = 0; k < 3; k++) out[k] = NULL, out_len[k] = 0;
  if (where_cap > 0) where[0] = 0;
  if (err_cap > 0) err[0] = 0;
  memset(&r, 0, sizeof(r));
  memset(&s, 0, sizeof(s));
  if (is_file(disc_zip)) {
    FILE* f = open_utf8(disc_zip);
    if (!f) {
      set_err(err, err_cap, "cannot open ", disc_zip);
      return -1;
    }
    r.f = f;
    r.size = file_size(f);
    rc = zip_read_named(&r, "", want, 3, out, out_len, got, err, err_cap);
    fclose(f);
    status = 1;
    set_err(where, where_cap, "FM4's disc", NULL);
  } else {
    char package[512], zip[1024], display[512];
    int found = index_lookup(index, low, package, zip, display, sizeof(package));
    if (found < 0) {
      set_err(err, err_cap, "the FM4 package index does not read: ", index);
      return -1;
    }
    if (found == 0) return 0;
    set_err(where, where_cap, display, NULL);
    join(path, sizeof(path), disc2, package);
    if (!is_file(path)) join(path, sizeof(path), downloads, package);
    if (is_file(path)) {
      int64_t e;
      if (st_open(&s, path, err, err_cap)) return -1;
      for (e = 0; e < s.n; e++) {
        char p[2048];
        if (s.e[e].dir) continue;
        st_path(&s, e, p, sizeof(p));
        if (!strcmp(p, zip)) break;
      }
      if (e == s.n) {
        set_err(err, err_cap, "the package lacks its zip ", zip);
        st_close(&s);
        return -1;
      }
      if (src_entry(&r, &s, s.e + e)) {
        free(r.blocks);
        st_close(&s);
        set_err(err, err_cap, "the package is cut short: ", path);
        return -1;
      }
      status = 2;
    } else if (store && store[0]) {
      char sp[2048];
      FILE* f;
      join(sp, sizeof(sp), store, package);
      join(path, sizeof(path), sp, zip);
      if (!is_file(path)) return 0;
      f = open_utf8(path);
      if (!f) {
        set_err(err, err_cap, "cannot open ", path);
        return -1;
      }
      r.f = f;
      r.size = file_size(f);
      status = 3;
    } else {
      return 0;
    }
    snprintf(prefix, sizeof(prefix), "media/cars/%s/", low);
    rc = zip_read_named(&r, prefix, want, 3, out, out_len, got, err, err_cap);
    free(r.blocks);
    if (status == 2)
      st_close(&s);
    else
      fclose(r.f);
  }
  if (rc == 0 && !(got[0] && got[1] && got[2])) {
    set_err(err, err_cap, "a body model is missing from ", where);
    rc = -1;
  }
  if (rc) {
    for (k = 0; k < 3; k++) free(out[k]), out[k] = NULL, out_len[k] = 0;
    return -1;
  }
  return status;
}
