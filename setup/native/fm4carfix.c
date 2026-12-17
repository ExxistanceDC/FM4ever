/* fm4carfix: fixes of FM4's own car models, made on the player's PC from their own files.
 * FM4ever Setup builds it in (core/src/car_fixes.cpp: reads the player's car files, checks their SHA-256s, writes the
 * fixed files into an override package); fm4native exports the same functions for the byte proof against the reference
 * prototype. No byte of an FM4 file is in this source: the table names parts, the fix is
 * made from the player's own models, and every result is checked against its recorded SHA-256.
 *
 * The fault: FM4 picks a car's exhaust parts
 * by name over the merged part list of its loaded model files (sub_82911BD0) and shows every part of the chosen names.
 * A tip that exists, or is named, in only one of a car's two model files - <media>_lod0.carbin (top detail) and
 * <media>.carbin (LOD1-5) - is drawn at one level of detail and missing at the other. The operations, each on one of
 * the two files (FILE_TOP / FILE_LOWER):
 *   FM4CARFIX_LOD1_TO_LOD0  (top) a part of the lower-detail file copied in as a new part, its LOD1 mesh drawn at
 *                           LOD0: the vertex pool as it is, the LOD1 subsections only (LOD 0, indices widened to 32
 *                           bits, strip restarts 0xFFFF -> 0x00FFFFFF), each subsection's UV0 transform onto one point
 *                           (scale 0): the median UV0 of the top-detail part `b`'s subsection of the same material, as
 *                           stored (the lower file's UVs address the 1024 sheet, not the 2048 top-detail one), else of
 *                           the first top-detail part (file order) with a LOD0 subsection of that material;
 *   FM4CARFIX_COPY_MOVE     a part `a` of the file copied as a new part named `b`, moved by the other file's part `d`'s
 *                           offset minus its part `c`'s (the same tip Turn 10 placed elsewhere for a kit bumper): only
 *                           the part's offset changes; vertices, UVs, damage stream as they are;
 *   FM4CARFIX_RENAME        a part `a` renamed `b`.
 * Every lookup is in the two files as read (an earlier operation's result is not seen by a later one); new parts go at
 * the end of the part list in the table's order, their subsections at the end of their LOD's draw lists.
 *
 * The .carbin layout (scripts\data\carbin.py, big-endian): a 0x154-byte body head (u32 2 first); the model: u32
 * version 0x10, a, b, n1, c, n1 x 0x8C, 0x340 bytes, u32 k, 2k u32-counted draw lists (0..k-1 transparent, k..2k-1
 * opaque, one per LOD of the file in order; entry = part << 16 | subsection), u32 d, u32 part count, the parts, a
 * 24-byte trailer. A part: u32 5, 36 bytes (offset: 3 floats, box), 28 bytes, u32 n + 16n bytes, 4 bytes, u32 m + 2m
 * bytes, 12 bytes, u8-length name, LOD1-5 pool, u32, u32 subsection count + subsections, LOD0 pool, u32, u8 flag (a
 * damage stream), two per-vertex pools. A pool: u32 version, count, stride (version >= 3: u32 flag, and a u32 value when
 * the flag is set), count x stride bytes. A subsection: 5 bytes, 32 bytes (UV transforms), 36 bytes, u32-length
 * material, i32 LOD, u32 primitive, 24 bytes, 32 bytes, the index buffer (u32 version, version >= 4: u32, i32 count, i32
 * size, count x size bytes), 4 bytes.
 *
 * Plain portable C99: no Python headers, no platform APIs. Arithmetic is the reference's (doubles, left to right, no
 * fused multiply-adds), rounded to float as struct.pack does. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(FM4NATIVE_STATIC)
#define FM4CARFIX_API
#elif defined(_WIN32)
#define FM4CARFIX_API __declspec(dllexport)
#else
#define FM4CARFIX_API __attribute__((visibility("default")))
#endif

/* The interface version: the C++ step and check it before use. 2: a row may change either file, and
 * Disc 1 cars (no package). */
#define FM4CARFIX_VERSION 2

#define FM4CARFIX_LOD1_TO_LOD0 1
#define FM4CARFIX_RENAME 2
#define FM4CARFIX_COPY_MOVE 3

#define FILE_TOP 0
#define FILE_LOWER 1

typedef struct {
  int kind, file;
  const char *a, *b, *c, *d;
} CarfixOp;

typedef struct {
  const char* media;   /* the car's MediaName */
  const char* package; /* the FM4 package holding it, as installed in the content store; "" = Disc 1 */
  const char* zip;     /* the zip in that package ('/'-separated, below the package folder); "" for Disc 1, whose
                          car zip is Media/cars/<media>.zip with the files at its root */
  const char *lod0_sha256, *lod_sha256;  /* the player's two model files */
  const char *out0_sha256, *out1_sha256; /* the fixed files; "" for a file the row leaves as it is */
  const CarfixOp* ops;
  int n_ops;
} CarfixRow;

#define L2L(part, uv) {FM4CARFIX_LOD1_TO_LOD0, FILE_TOP, part, uv, NULL, NULL}
#define REN(file, part, to) {FM4CARFIX_RENAME, file, part, to, NULL, NULL}
#define MOVE(file, src, name, from, to) {FM4CARFIX_COPY_MOVE, file, src, name, from, to}
#define ROW(media, pkg, zip, s0, s1, o0, o1, ops) {media, pkg, zip, s0, s1, o0, o1, ops, (int)(sizeof ops / sizeof ops[0])}

/* SEA_LeonCupra_07 (Disc 2's 2006-Current Model Year Car Pack): the ABT Sportsline rear bumper (bumperRc) has its
 * two round tips only in the lower-detail file; the stock tip is exhausta
 * at top detail and exhaustLa below. ("dual rounds look the best").*/
static const CarfixOp kLeon[] = {L2L("exhaustLc", "exhausta"), L2L("exhaustRc", "exhausta"),
                                 REN(FILE_TOP, "exhausta", "exhaustLa")};
/* (pictures):
 * CHE_Volt_11 (Disc 1): the stock tip is exhaust at top detail, exhaustLa below. */
static const CarfixOp kVolt[] = {REN(FILE_TOP, "exhaust", "exhaustLa")};
/* PEU_205T16_84 (downloaded pack 38): the stock tip's LOD1 mesh is the lower file's exhausta, its LOD2-4 exhaustLa. */
static const CarfixOp kPeu205[] = {REN(FILE_LOWER, "exhausta", "exhaustLa")};
/* ACU_NSX_05 (Disc 2 pack 2): bumper d's tips (3 cm above the stock ones) exist only at top detail. */
static const CarfixOp kNsx[] = {MOVE(FILE_LOWER, "exhaustLa", "exhaustLd", "exhaustLa", "exhaustLd"),
                                MOVE(FILE_LOWER, "exhaustRa", "exhaustRd", "exhaustRa", "exhaustRd")};
/* Kit tips that exist only in the lower-detail file, each Turn 10's stock tip moved: the stock top-detail tip moved
 * the same way. ACU_IntegraR_01 bumper j, FOR_FocusSVT_03 g (tip f moved), SUB_WRXSTi_04 b and d,
 * DOD_ChargerSRT8_06 b, MIN_CooperS_03 f, HON_CRXsi_91 f. */
static const CarfixOp kIntegra[] = {MOVE(FILE_TOP, "exhaustRa", "exhaustRj", "exhaustRa", "exhaustRj")};
static const CarfixOp kFocus[] = {MOVE(FILE_TOP, "exhaustf", "exhaustg", "exhaustf", "exhaustg")};
static const CarfixOp kWrx[] = {MOVE(FILE_TOP, "exhausta", "exhaustb", "exhausta", "exhaustb"),
                                MOVE(FILE_TOP, "exhausta", "exhaustd", "exhausta", "exhaustd")};
static const CarfixOp kCharger[] = {MOVE(FILE_TOP, "exhaustLa", "exhaustLb", "exhaustLa", "exhaustLb"),
                                    MOVE(FILE_TOP, "exhaustRa", "exhaustRb", "exhaustRa", "exhaustRb")};
static const CarfixOp kMini[] = {MOVE(FILE_TOP, "exhausta", "exhaustf", "exhausta", "exhaustf")};
static const CarfixOp kCrx[] = {MOVE(FILE_TOP, "exhausta", "exhaustf", "exhausta", "exhaustf")};
/* MAZ_Miata_94 (Disc 1) bumper c: its own chrome tip, only in the lower-detail file. */
static const CarfixOp kMiata[] = {L2L("exhaustRc", "exhaustRa")};

/* Each row: MediaName, package, zip (both "" for a Disc 1 car), the two model files' SHA-256s, the fixed files'. The
 * packages: Disc 2's packs 1-3 (4d5309100000000N), the downloaded pack 38 (its content file name). */
static const CarfixRow kRows[] = {
    ROW("SEA_LeonCupra_07", "4d53091000000003", "Media/DLCZips/0003_pri_65.zip", "1f07f64322b0f4514609e3e3b304745cc34d71ef17c96b773513ec6575559b63",
        "10de9c977d434ba1dc972583cb2dbf0aa8cd92039a5c3811712ba454fa542e73",
        "ce8d1421abab3e782fb1f28440565bda1c9f2b39fd1434eed047a6e1c22a1faf", "", kLeon),
    ROW("CHE_Volt_11", "", "", "6681c2109d2165870927ee314a6be914a9ea9e3ad4fd7765829804b3992b8c1c",
        "08dd92eaccb6d2c843c1f2246927bf81586f7d0bd0294cea4be43f288bddb13f",
        "01c3b8aaaeb47dcca84840e3ba5aec8cb3fcb9cbd992d3bc9c06cdf6cd1cb3e3", "", kVolt),
    ROW("PEU_205T16_84", "D620E4F8AFFB94F47E8E307CDAF7DFAFB344C35C4D", "Media/DLCZips/38_pri_65.zip", "b8b70e1f764c71c03fe432aa248af09bfde02b338c96d1dbd1af883d72a00fa8",
        "bc79e30e0a6991028d13f51c9639fa56d5a6f0542862c0b4d7bc48456d7d1dec", "",
        "aa04bc6233a774e3e8aa032f906186eb25cf67fd882135d0d586b1a0bad272ba", kPeu205),
    ROW("ACU_NSX_05", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "632ec11c78ec55dbe21d787dc9b7c5baced541d74841ce9d449011c3c201a8e6",
        "e83bc4732b3cb715089a6e997b09a9b4079013ae4f3600f79a12b689d184aac9", "",
        "d594472e1b6f010e2c6e27e65cc703fb56fee68343435c9db51d3f4f7626addd", kNsx),
    ROW("ACU_IntegraR_01", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "5ab62c466429b361de9039ef0b5aa83efe51e25bed3958d7300201cc3fdce5d8",
        "2079a7c1ca3e0f9913bacb3d0c597f9da5d1ea42f49212bcc9990593bf2c030f",
        "f3e243da37b3d444119afaf9a033379cc23d31486d1d995b73a76d25d22276cb", "", kIntegra),
    ROW("FOR_FocusSVT_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "e5ba75c1cec111f12c378073d36f521b82498d9fbb8076f4fd77b78e90e9603e",
        "c3f75c55616f45c0215c4fdba719d28fdcfa7f0d9843fb23201945b96d6c71aa",
        "e048c41becd65257381a5b8bec79a4b7441d72d0718b450c3f9a14fd2309da42", "", kFocus),
    ROW("SUB_WRXSTi_04", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "ddf610194761bec93cc40ace0589ac0f4712745ce43358a4b4194061cb4d4afd",
        "e0ec74b9155cbad20010dfea744dd5776ee256f5c97c12bb8c492cfe200f6ef8",
        "d623b9a5908a02288dfcc015d962c185ecd1e8c893a5963158d257e5d5d73746", "", kWrx),
    ROW("DOD_ChargerSRT8_06", "4d53091000000003", "Media/DLCZips/0003_pri_65.zip", "a25a243812507738791c6a542d1b26f70c9e263421e44143be49e2536a9ba982",
        "f07c5c0cbcf14bb8638c143af448d919e962db1c407e632d73562a3538a0c805",
        "4813e630f129c0ed8c79b36aebae38436482f2a48edddaffc4623b04f373727a", "", kCharger),
    ROW("MIN_CooperS_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "65db45606347ea30c080afac3d39cb520eaf3411715264fbec3cffd922de256c",
        "c5cb71b2c9c2ef0aa733c215ba20e954f8e11ae75baad608e26f876f9fd3747b",
        "81c9038df2419e62b4ea50754175358c0cb0e4fc24d13ab5aba44d9499243417", "", kMini),
    ROW("HON_CRXsi_91", "4d53091000000001", "Media/DLCZips/0001_pri_65.zip", "618b79e45c6b93466e6f454e7f008c9578b1183fc11f56492eac607893ec5c3f",
        "5e73107db635973443b429e0a2b3b2bc0eb59f0d90c6b0b17c30fd4bf4da92ac",
        "9de390e28430bbe493d3e6704a47f489feb7ceb7f61f6a9cde8246a2ec54271d", "", kCrx),
    ROW("MAZ_Miata_94", "", "", "ace8f48bc233f754e2ff0e594f7e45d66360d2c9da5863eb662dbc3c804a1ee0",
        "1102bfa1dd6cb5ea3f2c0db14d477c4346fb58a21fe38b8a871965cd362283ed",
        "fce7a82229eab736a1c48fb69c2b30c6b2a623f802755242f30f52b6fcdc56bb", "", kMiata),
};
#define N_ROWS ((int)(sizeof kRows / sizeof kRows[0]))

/* ---------------------------------------------------------------------------------------------------------------
 * Reading */

typedef struct {
  const uint8_t* d;
  size_t n, p;
  int bad;
} Rd;

static uint32_t rd_u32(Rd* r) {
  uint32_t v;
  if (r->bad || r->p > r->n || r->n - r->p < 4) {
    r->bad = 1;
    return 0;
  }
  v = ((uint32_t)r->d[r->p] << 24) | ((uint32_t)r->d[r->p + 1] << 16) | ((uint32_t)r->d[r->p + 2] << 8) | r->d[r->p + 3];
  r->p += 4;
  return v;
}

static uint8_t rd_u8(Rd* r) {
  if (r->bad || r->p >= r->n) {
    r->bad = 1;
    return 0;
  }
  return r->d[r->p++];
}

static void rd_skip(Rd* r, uint64_t k) {
  if (r->bad || r->p > r->n || k > (uint64_t)(r->n - r->p)) {
    r->bad = 1;
    return;
  }
  r->p += (size_t)k;
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

typedef struct {
  size_t start, end; /* the whole pool record */
  uint32_t version, count, stride;
  size_t data; /* its vertex bytes */
} Pool;

typedef struct {
  size_t start, end;
  size_t uvx;                  /* the 32 UV-transform bytes */
  size_t mat;                  /* the material's bytes */
  uint32_t mat_len;
  int32_t lod;
  size_t ib;                   /* the index buffer record's start */
  uint32_t ib_version;
  int32_t ib_count, ib_size;
  size_t ib_data;
  size_t tail;                 /* the 4 bytes after the index buffer */
} Sub;

#define MAX_SUBS 512

typedef struct {
  size_t start, end;
  size_t name;                 /* the name's length byte */
  uint8_t name_len;
  Pool pool_lod, pool_lod0, aux_lod, aux_lod0;
  size_t subs_count_at;        /* the u32 subsection count */
  int n_subs;
  Sub subs[MAX_SUBS];
  size_t after_pool_lod0;      /* the u32 after the LOD0 pool */
  uint8_t flag;
} Part;

static void read_pool(Rd* r, Pool* p) {
  p->start = r->p;
  p->version = rd_u32(r);
  p->count = rd_u32(r);
  p->stride = rd_u32(r);
  if (p->version >= 3) {
    if (rd_u32(r)) rd_skip(r, 4);
  }
  p->data = r->p;
  rd_skip(r, (uint64_t)p->count * p->stride);
  p->end = r->p;
}

static void read_part(Rd* r, Part* p) {
  uint32_t n16, m2, ns;
  int i;
  p->start = r->p;
  if (rd_u32(r) != 5) r->bad = 1;
  rd_skip(r, 36 + 28);
  n16 = rd_u32(r);
  rd_skip(r, (uint64_t)16 * n16);
  rd_skip(r, 4);
  m2 = rd_u32(r);
  rd_skip(r, (uint64_t)2 * m2);
  rd_skip(r, 12);
  p->name = r->p;
  p->name_len = rd_u8(r);
  rd_skip(r, p->name_len);
  read_pool(r, &p->pool_lod);
  rd_skip(r, 4);
  p->subs_count_at = r->p;
  ns = rd_u32(r);
  if (ns > MAX_SUBS) {
    r->bad = 1;
    return;
  }
  p->n_subs = (int)ns;
  for (i = 0; i < p->n_subs && !r->bad; ++i) {
    Sub* s = &p->subs[i];
    s->start = r->p;
    rd_skip(r, 5);
    s->uvx = r->p;
    rd_skip(r, 32 + 36);
    s->mat_len = rd_u32(r);
    if (s->mat_len > 256) r->bad = 1;
    s->mat = r->p;
    rd_skip(r, s->mat_len);
    s->lod = (int32_t)rd_u32(r);
    rd_skip(r, 4 + 24 + 32);
    s->ib = r->p;
    s->ib_version = rd_u32(r);
    if (s->ib_version >= 4) rd_skip(r, 4);
    s->ib_count = (int32_t)rd_u32(r);
    s->ib_size = (int32_t)rd_u32(r);
    if (s->ib_count < 0 || (s->ib_size != 2 && s->ib_size != 4)) r->bad = 1;
    s->ib_data = r->p;
    rd_skip(r, (uint64_t)(uint32_t)s->ib_count * (uint32_t)s->ib_size);
    s->tail = r->p;
    rd_skip(r, 4);
    s->end = r->p;
  }
  read_pool(r, &p->pool_lod0);
  p->after_pool_lod0 = r->p;
  rd_skip(r, 4);
  p->flag = rd_u8(r);
  read_pool(r, &p->aux_lod);
  read_pool(r, &p->aux_lod0);
  p->end = r->p;
}

#define BODY_HEAD 0x154
#define TRAILER 24
#define MAX_PARTS 1024
#define MAX_LISTS 64

typedef struct {
  const uint8_t* d;
  size_t n;
  size_t lists_k_at;           /* the u32 k */
  uint32_t k;
  size_t lists_at[MAX_LISTS];  /* each list's u32 length */
  uint32_t list_len[MAX_LISTS];
  size_t d_at;                 /* the u32 d after the lists */
  int n_parts;
  Part* parts;                 /* n_parts */
  size_t trailer;
} Model;

static int read_model(const uint8_t* d, size_t n, Model* m, char* err, size_t err_size) {
  Rd r;
  uint32_t ver, n1, i, np;
  memset(m, 0, sizeof *m);
  m->d = d;
  m->n = n;
  r.d = d;
  r.n = n;
  r.p = 0;
  r.bad = 0;
  if (n < BODY_HEAD + 4 || be32(d) != 2) {
    snprintf(err, err_size, "not an FM4 body model");
    return -1;
  }
  r.p = BODY_HEAD;
  ver = rd_u32(&r);
  if (ver != 0x10) {
    snprintf(err, err_size, "model version %#x", (unsigned)ver);
    return -1;
  }
  rd_skip(&r, 8);
  n1 = rd_u32(&r);
  rd_skip(&r, 4);
  rd_skip(&r, (uint64_t)0x8C * n1 + 0x340);
  m->lists_k_at = r.p;
  m->k = rd_u32(&r);
  if (m->k == 0 || 2 * m->k > MAX_LISTS) {
    snprintf(err, err_size, "%u draw-list LODs", (unsigned)m->k);
    return -1;
  }
  for (i = 0; i < 2 * m->k && !r.bad; ++i) {
    m->lists_at[i] = r.p;
    m->list_len[i] = rd_u32(&r);
    rd_skip(&r, (uint64_t)4 * m->list_len[i]);
  }
  m->d_at = r.p;
  rd_skip(&r, 4);
  np = rd_u32(&r);
  if (r.bad || np > MAX_PARTS) {
    snprintf(err, err_size, "a damaged model header");
    return -1;
  }
  m->parts = (Part*)calloc(np ? np : 1, sizeof(Part));
  if (!m->parts) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  m->n_parts = (int)np;
  for (i = 0; i < np && !r.bad; ++i) read_part(&r, &m->parts[i]);
  m->trailer = r.p;
  rd_skip(&r, TRAILER);
  if (r.bad || r.p != n) {
    snprintf(err, err_size, "the model does not read to its end");
    free(m->parts);
    m->parts = NULL;
    return -1;
  }
  return 0;
}

static int name_is(const Model* m, const Part* p, const char* name) {
  return name && p->name_len == strlen(name) && memcmp(m->d + p->name + 1, name, p->name_len) == 0;
}

static int find_part(const Model* m, const char* name) {
  int i;
  for (i = 0; i < m->n_parts; ++i) {
    if (name_is(m, &m->parts[i], name)) return i;
  }
  return -1;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Writing */

typedef struct {
  uint8_t* d;
  size_t cap, n;
  int bad;
} Wr;

static void put(Wr* w, const void* src, size_t k) {
  if (w->bad || k > w->cap - w->n) {
    w->bad = 1;
    return;
  }
  if (k) memcpy(w->d + w->n, src, k);
  w->n += k;
}

static void put_u32(Wr* w, uint32_t v) {
  uint8_t b[4];
  b[0] = (uint8_t)(v >> 24);
  b[1] = (uint8_t)(v >> 16);
  b[2] = (uint8_t)(v >> 8);
  b[3] = (uint8_t)v;
  put(w, b, 4);
}

static void put_f32(Wr* w, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  put_u32(w, v);
}

static int cmp_double(const void* a, const void* b) {
  const double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

static float f32_at(const uint8_t* p) {
  uint32_t v = be32(p);
  float f;
  memcpy(&f, &v, 4);
  return f;
}

static double median(double* v, size_t n) {
  qsort(v, n, sizeof(double), cmp_double);
  if (n & 1) return v[n / 2];
  return (v[n / 2 - 1] + v[n / 2]) / 2;
}

/* The median UV0 (as stored) of part p's first LOD0 subsection of `material`: 0 and (u, v); 1 if p has none; -1 on a
 * fault. */
static int part_point_uv(const Model* m, const Part* p, const uint8_t* mat, uint32_t mat_len, double* u, double* v) {
  int i;
  for (i = 0; i < p->n_subs; ++i) {
    const Sub* s = &p->subs[i];
    double t0, t1, t2, t3, *us, *vs;
    uint8_t* seen;
    size_t k, nv = 0;
    if (s->lod != 0 || s->mat_len != mat_len || memcmp(m->d + s->mat, mat, mat_len) != 0) continue;
    t0 = f32_at(m->d + s->uvx);
    t1 = f32_at(m->d + s->uvx + 4);
    t2 = f32_at(m->d + s->uvx + 8);
    t3 = f32_at(m->d + s->uvx + 12);
    if (!p->pool_lod0.count || p->pool_lod0.stride != 32) return -1;
    seen = (uint8_t*)calloc(p->pool_lod0.count, 1);
    us = (double*)malloc(sizeof(double) * p->pool_lod0.count);
    vs = (double*)malloc(sizeof(double) * p->pool_lod0.count);
    if (!seen || !us || !vs) {
      free(seen);
      free(us);
      free(vs);
      return -1;
    }
    for (k = 0; k < (size_t)s->ib_count; ++k) {
      const uint8_t* q = m->d + s->ib_data + k * (size_t)s->ib_size;
      uint32_t idx = s->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
      const uint8_t* vx;
      if (idx == 0xFFFFu || idx == 0x00FFFFFFu) continue; /* the reference skips both restart values */
      if (idx >= p->pool_lod0.count) {
        free(seen);
        free(us);
        free(vs);
        return -1;
      }
      if (seen[idx]) continue;
      seen[idx] = 1;
      vx = m->d + p->pool_lod0.data + (size_t)idx * 32;
      us[nv] = t0 + (double)((uint32_t)vx[8] << 8 | vx[9]) / 65535.0 * t1;
      vs[nv] = t2 + (double)((uint32_t)vx[10] << 8 | vx[11]) / 65535.0 * t3;
      ++nv;
    }
    if (nv) {
      *u = median(us, nv);
      *v = median(vs, nv);
    }
    free(seen);
    free(us);
    free(vs);
    return nv ? 0 : -1;
  }
  return 1;
}

/* The UV point for a material: the named part's subsection, else the first part (file order) that has one. */
static int point_uv(const Model* m, int named, const uint8_t* mat, uint32_t mat_len, double* u, double* v) {
  int i, rc = part_point_uv(m, &m->parts[named], mat, mat_len, u, v);
  for (i = 0; rc == 1 && i < m->n_parts; ++i) {
    if (i != named) rc = part_point_uv(m, &m->parts[i], mat, mat_len, u, v);
  }
  return rc;
}

/* A new part's subsection, for the draw lists. */
typedef struct {
  const uint8_t* mat;
  uint32_t mat_len;
  int32_t lod;
  int part, sub; /* the new part's index among the new parts, the subsection's index in it */
} NewSub;

#define MAX_NEW_SUBS (MAX_SUBS * 4)

static int add_new_sub(NewSub* ns, int* n, const uint8_t* mat, uint32_t mat_len, int32_t lod, int part, int sub,
                       char* err, size_t err_size) {
  if (*n >= MAX_NEW_SUBS) {
    snprintf(err, err_size, "too many subsections");
    return -1;
  }
  ns[*n].mat = mat;
  ns[*n].mat_len = mat_len;
  ns[*n].lod = lod;
  ns[*n].part = part;
  ns[*n].sub = sub;
  ++*n;
  return 0;
}

/* FM4CARFIX_LOD1_TO_LOD0: the lower-detail part src as a top-detail part, written to w. */
static int write_lod1_part(Wr* w, const Model* lo, const Part* src, const Model* top, int uvp, int new_index,
                           NewSub* ns, int* n_ns, char* err, size_t err_size) {
  const uint8_t* d = lo->d;
  int i, n = 0, j = 0;
  if (src->flag) {
    snprintf(err, err_size, "a part with a damage stream is not handled");
    return -1;
  }
  /* version .. name: as it is */
  put(w, d + src->start, src->name + 1 + src->name_len - src->start);
  /* LOD1-5 pool: the source's (empty) LOD0 pool record */
  put(w, d + src->pool_lod0.start, src->pool_lod0.end - src->pool_lod0.start);
  /* the u32 before the subsection count */
  put(w, d + src->subs_count_at - 4, 4);
  for (i = 0; i < src->n_subs; ++i) n += src->subs[i].lod == 1;
  put_u32(w, (uint32_t)n);
  for (i = 0; i < src->n_subs; ++i) {
    const Sub* s = &src->subs[i];
    double u = 0, v = 0;
    int32_t k;
    if (s->lod != 1) continue;
    if (point_uv(top, uvp, d + s->mat, s->mat_len, &u, &v) != 0) {
      snprintf(err, err_size, "no %.*s subsection to take the UVs from", (int)s->mat_len, (const char*)(d + s->mat));
      return -1;
    }
    if (s->ib_version >= 4) {
      snprintf(err, err_size, "an index buffer of version %u", (unsigned)s->ib_version);
      return -1;
    }
    put(w, d + s->start, 5);
    put_f32(w, (float)u);
    put_f32(w, 0.0f);
    put_f32(w, (float)v);
    put_f32(w, 0.0f);
    put(w, d + s->uvx + 16, 16 + 36 + 4 + s->mat_len); /* the rest of the UV transforms .. the material */
    put_u32(w, 0);                                       /* LOD 0 */
    put(w, d + s->mat + s->mat_len + 4, 4 + 24 + 32);    /* primitive .. the 32 bytes */
    put_u32(w, s->ib_version);
    put_u32(w, (uint32_t)s->ib_count);
    put_u32(w, 4);
    for (k = 0; k < s->ib_count; ++k) {
      const uint8_t* q = d + s->ib_data + (size_t)k * (size_t)s->ib_size;
      uint32_t idx = s->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
      put_u32(w, idx == 0xFFFFu ? 0x00FFFFFFu : idx);
    }
    put(w, d + s->tail, 4);
    if (add_new_sub(ns, n_ns, d + s->mat, s->mat_len, 0, new_index, j++, err, err_size) != 0) return -1;
  }
  /* LOD0 pool: the source's LOD1-5 pool; then its u32, flag, and both per-vertex pools as the source's empty LOD0 one */
  put(w, d + src->pool_lod.start, src->pool_lod.end - src->pool_lod.start);
  put(w, d + src->after_pool_lod0, 5);
  put(w, d + src->aux_lod0.start, src->aux_lod0.end - src->aux_lod0.start);
  put(w, d + src->aux_lod0.start, src->aux_lod0.end - src->aux_lod0.start);
  return w->bad ? -1 : 0;
}

/* FM4CARFIX_COPY_MOVE: part src of m as a new part `name`, its offset moved by other's `to` offset minus `from`'s. */
static int write_moved_part(Wr* w, const Model* m, const Part* src, const char* name, const Model* other,
                            const Part* from, const Part* to, int new_index, NewSub* ns, int* n_ns, char* err,
                            size_t err_size) {
  const uint8_t* d = m->d;
  const uint8_t len = (uint8_t)strlen(name);
  int k;
  put(w, d + src->start, 4);
  for (k = 0; k < 3; ++k) {
    const double f = f32_at(d + src->start + 4 + 4 * k);
    const double a = f32_at(other->d + from->start + 4 + 4 * k);
    const double b = f32_at(other->d + to->start + 4 + 4 * k);
    put_f32(w, (float)(f + (b - a)));
  }
  put(w, d + src->start + 16, src->name - (src->start + 16));
  put(w, &len, 1);
  put(w, name, len);
  put(w, d + src->name + 1 + src->name_len, src->end - (src->name + 1 + src->name_len));
  for (k = 0; k < src->n_subs; ++k) {
    const Sub* s = &src->subs[k];
    if (add_new_sub(ns, n_ns, d + s->mat, s->mat_len, s->lod, new_index, k, err, err_size) != 0) return -1;
  }
  return w->bad ? -1 : 0;
}

static int is_transparent(const uint8_t* mat, uint32_t len) {
  static const char* t[] = {"window", "glass", "detail_glass_red", "detail_glass_clear", "detail_glass_amber",
                            "blur_rim", "chrome_blur_rim", "lights_glass", "red_glass", "window_2", "glass_2",
                            "frontwindow", "frontwindow_2", "inside_window", "cockpit_glass"};
  size_t i, j;
  for (i = 0; i < sizeof t / sizeof t[0]; ++i) {
    if (strlen(t[i]) != len) continue;
    for (j = 0; j < len; ++j) {
      char c = (char)mat[j];
      if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
      if (c != t[i][j]) break;
    }
    if (j == len) return 1;
  }
  return 0;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Interface */

FM4CARFIX_API int fm4carfix_version(void) { return FM4CARFIX_VERSION; }

FM4CARFIX_API int fm4carfix_count(void) { return N_ROWS; }

/* Row i's facts (static strings; package and zip "" for a Disc 1 car, an out hash "" for a file the row leaves as it
 * is); -1 for no such row. */
FM4CARFIX_API int fm4carfix_row(int i, const char** media, const char** package, const char** zip,
                                const char** lod0_sha256, const char** lod_sha256, const char** out0_sha256,
                                const char** out1_sha256) {
  if (i < 0 || i >= N_ROWS) return -1;
  if (media) *media = kRows[i].media;
  if (package) *package = kRows[i].package;
  if (zip) *zip = kRows[i].zip;
  if (lod0_sha256) *lod0_sha256 = kRows[i].lod0_sha256;
  if (lod_sha256) *lod_sha256 = kRows[i].lod_sha256;
  if (out0_sha256) *out0_sha256 = kRows[i].out0_sha256;
  if (out1_sha256) *out1_sha256 = kRows[i].out1_sha256;
  return 0;
}

/* Room enough for row i's output, either file, from model files of these sizes. */
FM4CARFIX_API size_t fm4carfix_bound(int i, size_t lod0_size, size_t lod_size) {
  (void)i;
  return 2 * lod0_size + 2 * lod_size + 65536;
}

/* Row i's fixed file `file` (0 the top-detail file, 1 the lower-detail one) from the car's two model files (their
 * hashes are the caller's check): 0 and *out_size; 1 when the row leaves that file as it is (nothing written); -1 with
 * err. out: fm4carfix_bound bytes. */
FM4CARFIX_API int fm4carfix_apply(int i, int file, const uint8_t* lod0, size_t lod0_size, const uint8_t* lod,
                                  size_t lod_size, uint8_t* out, size_t out_cap, size_t* out_size, char* err,
                                  size_t err_size) {
  Model top, lo;
  const Model *m, *other;
  Wr w, pw;
  const CarfixRow* row;
  NewSub* ns = NULL;
  int n_ns = 0, n_new = 0, o, pi, rc = -1, any = 0;
  const char* new_names[64];
  int32_t lods[64];
  int n_lods = 0;
  uint32_t li;
  pw.d = NULL;
  if (err && err_size) err[0] = 0;
  if (i < 0 || i >= N_ROWS || (file != FILE_TOP && file != FILE_LOWER)) {
    snprintf(err, err_size, "no fix %d / file %d", i, file);
    return -1;
  }
  row = &kRows[i];
  for (o = 0; o < row->n_ops; ++o) any |= row->ops[o].file == file;
  if (!any) {
    *out_size = 0;
    return 1;
  }
  if (read_model(lod0, lod0_size, &top, err, err_size) != 0) return -1;
  if (read_model(lod, lod_size, &lo, err, err_size) != 0) {
    free(top.parts);
    return -1;
  }
  m = file == FILE_TOP ? &top : &lo;
  other = file == FILE_TOP ? &lo : &top;
  ns = (NewSub*)calloc(MAX_NEW_SUBS, sizeof(NewSub));
  pw.cap = 2 * (lod0_size + lod_size) + 65536;
  pw.d = (uint8_t*)malloc(pw.cap);
  pw.n = 0;
  pw.bad = 0;
  if (!ns || !pw.d) {
    snprintf(err, err_size, "out of memory");
    goto done;
  }
  /* The new parts first, into a buffer of their own: their subsections are needed for the draw lists, which come
   * before the parts. */
  for (o = 0; o < row->n_ops; ++o) {
    const CarfixOp* op = &row->ops[o];
    int k;
    if (op->file != file) continue;
    if (op->kind == FM4CARFIX_RENAME) {
      if (find_part(m, op->a) < 0 || strlen(op->b) > 255) {
        snprintf(err, err_size, "no %s to rename", op->a);
        goto done;
      }
      continue;
    }
    if (op->kind != FM4CARFIX_LOD1_TO_LOD0 && op->kind != FM4CARFIX_COPY_MOVE) {
      snprintf(err, err_size, "an unknown operation");
      goto done;
    }
    {
      const char* name = op->kind == FM4CARFIX_LOD1_TO_LOD0 ? op->a : op->b;
      if (find_part(m, name) >= 0 || strlen(name) > 255 || n_new >= 64) {
        snprintf(err, err_size, "%s is in the file already", name);
        goto done;
      }
      for (k = 0; k < n_new; ++k) {
        if (strcmp(new_names[k], name) == 0) {
          snprintf(err, err_size, "%s is made twice", name);
          goto done;
        }
      }
      new_names[n_new] = name;
    }
    if (op->kind == FM4CARFIX_LOD1_TO_LOD0) {
      const int sp = find_part(&lo, op->a), up = find_part(&top, op->b);
      if (file != FILE_TOP || sp < 0 || up < 0) {
        snprintf(err, err_size, "no %s to copy, or no %s", op->a, op->b);
        goto done;
      }
      if (write_lod1_part(&pw, &lo, &lo.parts[sp], &top, up, n_new, ns, &n_ns, err, err_size) != 0) goto done;
    } else {
      const int sp = find_part(m, op->a), fp = find_part(other, op->c), tp = find_part(other, op->d);
      if (sp < 0 || fp < 0 || tp < 0) {
        snprintf(err, err_size, "no %s to copy, or no %s / %s in the other file", op->a, op->c, op->d);
        goto done;
      }
      if (write_moved_part(&pw, m, &m->parts[sp], op->b, other, &other->parts[fp], &other->parts[tp], n_new, ns,
                           &n_ns, err, err_size) != 0)
        goto done;
    }
    ++n_new;
  }
  if (pw.bad) {
    snprintf(err, err_size, "the new parts do not fit");
    goto done;
  }
  /* The file's LODs in order (the reference: every subsection's LOD, the new ones included), one draw-list pair each. */
  for (pi = 0; pi <= m->n_parts; ++pi) {
    int s, n = pi < m->n_parts ? m->parts[pi].n_subs : n_ns;
    for (s = 0; s < n; ++s) {
      const int32_t lv = pi < m->n_parts ? m->parts[pi].subs[s].lod : ns[s].lod;
      int a, b;
      for (a = 0; a < n_lods && lods[a] < lv; ++a) {
      }
      if (a < n_lods && lods[a] == lv) continue;
      if (n_lods >= 64) {
        snprintf(err, err_size, "too many LODs");
        goto done;
      }
      for (b = n_lods; b > a; --b) lods[b] = lods[b - 1];
      lods[a] = lv;
      ++n_lods;
    }
  }
  /* the output: head .. lists */
  w.d = out;
  w.cap = out_cap;
  w.n = 0;
  w.bad = 0;
  put(&w, m->d, m->lists_k_at + 4);
  for (li = 0; li < 2 * m->k; ++li) {
    uint32_t add = 0;
    int s, pass;
    for (pass = 0; pass < 2; ++pass) {
      if (pass == 1) {
        put_u32(&w, m->list_len[li] + add);
        put(&w, m->d + m->lists_at[li] + 4, (size_t)4 * m->list_len[li]);
      }
      for (s = 0; s < n_ns; ++s) {
        int x;
        uint32_t target;
        for (x = 0; x < n_lods && lods[x] != ns[s].lod; ++x) {
        }
        if ((uint32_t)x >= m->k) {
          snprintf(err, err_size, "LOD%d has no draw list", (int)ns[s].lod);
          goto done;
        }
        target = is_transparent(ns[s].mat, ns[s].mat_len) ? (uint32_t)x : m->k + (uint32_t)x;
        if (target != li) continue;
        if (pass == 0)
          ++add;
        else
          put_u32(&w, ((uint32_t)(m->n_parts + ns[s].part) << 16) | (uint32_t)ns[s].sub);
      }
    }
  }
  put(&w, m->d + m->d_at, 4);
  put_u32(&w, (uint32_t)(m->n_parts + n_new));
  for (pi = 0; pi < m->n_parts; ++pi) {
    const Part* p = &m->parts[pi];
    const char* to = NULL;
    for (o = 0; o < row->n_ops; ++o) {
      const CarfixOp* op = &row->ops[o];
      if (op->file == file && op->kind == FM4CARFIX_RENAME && find_part(m, op->a) == pi) to = op->b; /* the first */
    }
    if (!to) {
      put(&w, m->d + p->start, p->end - p->start);
    } else {
      const uint8_t len = (uint8_t)strlen(to);
      put(&w, m->d + p->start, p->name - p->start);
      put(&w, &len, 1);
      put(&w, to, len);
      put(&w, m->d + p->name + 1 + p->name_len, p->end - (p->name + 1 + p->name_len));
    }
  }
  put(&w, pw.d, pw.n);
  put(&w, m->d + m->trailer, TRAILER);
  if (w.bad) {
    snprintf(err, err_size, "the output does not fit");
    goto done;
  }
  /* the result must read back as a model */
  {
    Model chk;
    if (read_model(out, w.n, &chk, err, err_size) != 0) goto done;
    if (chk.n_parts != m->n_parts + n_new) {
      snprintf(err, err_size, "the result has %d parts", chk.n_parts);
      free(chk.parts);
      goto done;
    }
    free(chk.parts);
  }
  *out_size = w.n;
  rc = 0;
done:
  free(pw.d);
  free(ns);
  free(top.parts);
  free(lo.parts);
  return rc;
}
