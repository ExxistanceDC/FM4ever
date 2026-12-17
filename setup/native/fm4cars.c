/* fm4cars: the slow loops of the Forza Horizon / FH2 and FM3 car converters (scripts\data\hzcar.py, kitfix.py,
 * fm3conv.py), as C for FM4ever Setup's conversion. scripts\data\car_native.py binds them with ctypes; the
 * converters require the library when one is named or sits beside the scripts and keep their Python as the reference
 * (FM4_NATIVE_PURE=1), proven byte for byte on every port. Each function does what the Python it replaces does, in the
 * same order of floating-point operations, so both give the same bytes.
 *
 * Plain portable C99: no Python headers, no platform APIs. Python floats are IEEE doubles, evaluated left to right
 * without fused multiply-adds; FP_CONTRACT is off here (and the build passes -ffp-contract=off where the compiler takes
 * it). Python's round() is round-half-to-even on the double: nearbyint() in the default rounding mode. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4CARS_API __declspec(dllexport)
#else
#define FM4CARS_API __attribute__((visibility("default")))
#endif

/* The interface version: car_native.py checks it before use. */
#define FM4CARS_VERSION 4

FM4CARS_API int fm4cars_version(void) { return FM4CARS_VERSION; }

/* ---------------------------------------------------------------------------------------------------------------
 * Shared helpers */

static uint32_t be16(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void put16(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}

/* Python's max(lo, min(hi, int(round(x)))) for a finite x; 0 when x is not finite (*bad set: Python raises there). */
static int32_t clamp_round(double x, int32_t lo, int32_t hi, int* bad) {
  double r;
  if (!isfinite(x)) {
    *bad = 1;
    return 0;
  }
  r = nearbyint(x);
  if (r > (double)hi) return hi;
  if (r < (double)lo) return lo;
  return (int32_t)r;
}
static int32_t s16(double v, int* bad) { return clamp_round(v * 32767.0, -32767, 32767, bad); }
static int32_t u16(double v, int* bad) { return clamp_round(v * 65535.0, 0, 65535, bad); }

/* ---------------------------------------------------------------------------------------------------------------
 * FM3 models (fm3conv.py): vertex decode, brake / wheel tangents, the 32-byte FM4 vertex encode */

/* fm3conv.H2F_FINITE: a FLOAT16 as a double, infinities / NaNs (exponent 31) as 0. */
static double h2f_finite(uint32_t h) {
  uint32_t e = (h >> 10) & 0x1F, m = h & 0x3FF;
  double v;
  if (e == 31) return 0.0;
  if (e == 0) v = ldexp((double)m, -24);
  else v = ldexp((double)(m + 1024), (int)e - 25);
  return (h & 0x8000) ? -v : v;
}

/* fm3conv.dec_111110 */
static void dec_111110(uint32_t w, double* out) {
  int32_t x = (int32_t)(w & 0x7FF), y = (int32_t)((w >> 11) & 0x7FF), z = (int32_t)((w >> 22) & 0x3FF);
  if (x & 0x400) x -= 0x800;
  if (y & 0x400) y -= 0x800;
  if (z & 0x200) z -= 0x400;
  out[0] = x / 1023.0;
  out[1] = y / 1023.0;
  out[2] = z / 511.0;
}

/* fm3conv.decode_pool for one pool of `n` vertices (kind 0 body / 40 bytes, 1 brake / 16, 2 wheel / 44): positions
 * (minus (0, 0, 0) when `sub_zero`, as the Python's offset), UV0, UV1 (zero for brakes and wheels), normals, body
 * tangents, body damage words (4 bytes each) and wheel morph steps. Returns the FLOAT16 infinities / NaNs counted. */
FM4CARS_API int64_t fm4cars_fm3_decode(const uint8_t* d, int64_t n, int64_t kind, int64_t sub_zero, double* pos,
                                       double* uv0, double* uv1, double* nrm, double* tan, uint8_t* damage,
                                       int64_t* morph) {
  const int64_t st = kind == 0 ? 40 : kind == 1 ? 16 : 44;
  int64_t i, bad = 0;
  int k;
  for (i = 0; i < n; i++) {
    const uint8_t* v = d + i * st;
    uint32_t hx[4], u[4];
    double w, p[3];
    int nu = kind == 0 ? 4 : 2;
    for (k = 0; k < 4; k++) hx[k] = be16(v + 2 * k);
    w = h2f_finite(hx[3]);
    p[0] = h2f_finite(hx[0]) * w;
    p[1] = h2f_finite(hx[1]) * w;
    p[2] = h2f_finite(hx[2]) * w;
    if (sub_zero) {
      p[0] = p[0] - 0.0;
      p[1] = p[1] - 0.0;
      p[2] = p[2] - 0.0;
    }
    pos[3 * i] = p[0];
    pos[3 * i + 1] = p[1];
    pos[3 * i + 2] = p[2];
    for (k = 0; k < nu; k++) u[k] = be16(v + 8 + 2 * k);
    uv0[2 * i] = h2f_finite(u[0]);
    uv0[2 * i + 1] = h2f_finite(u[1]);
    for (k = 0; k < 4; k++)
      if ((hx[k] & 0x7C00) == 0x7C00) bad++;
    for (k = 0; k < nu; k++)
      if ((u[k] & 0x7C00) == 0x7C00) bad++;
    if (kind == 0) {
      uv1[2 * i] = h2f_finite(u[2]);
      uv1[2 * i + 1] = h2f_finite(u[3]);
      dec_111110(be32(v + 16), nrm + 3 * i);
      dec_111110(be32(v + 36), tan + 3 * i);
      memcpy(damage + 4 * i, v + 28, 4);
    } else {
      uv1[2 * i] = 0.0;
      uv1[2 * i + 1] = 0.0;
      dec_111110(be32(v + 12), nrm + 3 * i);
      if (kind == 2) {
        uint32_t mw = be32(v + 24);
        int64_t y;
        if (mw == 0x3FF) {
          morph[i] = 0;
        } else {
          y = (int64_t)((mw >> 11) & 0x7FF);
          if (y & 0x400) y -= 0x800;
          morph[i] = y < 0 ? -y : y;
        }
      }
    }
  }
  return bad;
}

static double dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross3(const double* a, const double* b, double* o) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}
/* fm3conv._norm: 1 and the unit vector, 0 when the length is not above 1e-20 (the Python's None). */
static int norm3(const double* v, double* o) {
  double n = sqrt(dot3(v, v));
  if (!(n > 1e-20)) return 0;
  o[0] = v[0] / n;
  o[1] = v[1] / n;
  o[2] = v[2] / n;
  return 1;
}

/* fm3conv.triangles over one subsection's index buffer (big-endian, 2 or 4 bytes an index): calls f for every
 * triangle, in the Python's order. */
typedef void (*tri_fn)(void* ctx, int64_t a, int64_t b, int64_t c);
static int64_t idx_at(const uint8_t* ib, int64_t size, int64_t i) { return size == 2 ? be16(ib + 2 * i) : be32(ib + 4 * i); }
static void for_triangles(const uint8_t* ib, int64_t count, int64_t size, int64_t prim, tri_fn f, void* ctx) {
  int64_t i, start = 0;
  if (prim == 4) {
    for (i = 0; i < count - 2; i += 3) {
      int64_t a = idx_at(ib, size, i), b = idx_at(ib, size, i + 1), c = idx_at(ib, size, i + 2);
      if (a != b && b != c && a != c) f(ctx, a, b, c);
    }
    return;
  }
  for (i = 0; i <= count; i++) {
    int64_t v = i < count ? idx_at(ib, size, i) : -1;
    int restart = i == count || (size == 2 ? v == 0xFFFF : (v == 0xFFFFFF || v == 0xFFFFFFFF));
    if (restart) {
      int64_t k, len = i - start;
      for (k = 0; k + 2 < len; k++) {
        int64_t a = idx_at(ib, size, start + k), b = idx_at(ib, size, start + k + 1), c = idx_at(ib, size, start + k + 2);
        if (k & 1) {
          int64_t t = a;
          a = b;
          b = t;
        }
        if (a != b && b != c && a != c) f(ctx, a, b, c);
      }
      start = i + 1;
    }
  }
}

typedef struct {
  const double *pos, *uv;
  int64_t n;
  double* acc;
} tan_ctx;

static void tan_tri(void* vctx, int64_t a, int64_t b, int64_t c) {
  tan_ctx* x = (tan_ctx*)vctx;
  const double *pa, *pb, *pc, *ta, *tb, *tc;
  double e1[3], e2[3], du1, dv1, du2, dv2, r, raw[3], bt[3], cr[3], area;
  int64_t m = a > b ? a : b, k;
  int64_t ids[3];
  if (c > m) m = c;
  if (m >= x->n) return;
  pa = x->pos + 3 * a;
  pb = x->pos + 3 * b;
  pc = x->pos + 3 * c;
  e1[0] = pb[0] - pa[0];
  e1[1] = pb[1] - pa[1];
  e1[2] = pb[2] - pa[2];
  e2[0] = pc[0] - pa[0];
  e2[1] = pc[1] - pa[1];
  e2[2] = pc[2] - pa[2];
  ta = x->uv + 2 * a;
  tb = x->uv + 2 * b;
  tc = x->uv + 2 * c;
  du1 = tb[0] - ta[0];
  dv1 = tb[1] - ta[1];
  du2 = tc[0] - ta[0];
  dv2 = tc[1] - ta[1];
  r = du1 * dv2 - du2 * dv1;
  if (fabs(r) < 1e-20) return;
  raw[0] = (e2[0] * du1 - e1[0] * du2) / r;
  raw[1] = (e2[1] * du1 - e1[1] * du2) / r;
  raw[2] = (e2[2] * du1 - e1[2] * du2) / r;
  if (!norm3(raw, bt)) return;
  cross3(e1, e2, cr);
  area = 0.5 * sqrt(dot3(cr, cr));
  ids[0] = a;
  ids[1] = b;
  ids[2] = c;
  for (k = 0; k < 3; k++) {
    double* ac = x->acc + 3 * ids[k];
    ac[0] -= bt[0] * area;
    ac[1] -= bt[1] * area;
    ac[2] -= bt[2] * area;
  }
}

/* fm3conv.uv_tangents: `tan` (3n, zeroed here) and `has` (n: the Python's tuple, 0 its None). Subsections: `nsub`
 * index buffers concatenated in `ibs`, sub k at byte ib_off[k], with ib_count[k] indices of ib_size[k] bytes, prim. */
FM4CARS_API int64_t fm4cars_uv_tangents(const double* pos, const double* uv0, int64_t n, const uint8_t* ibs,
                                        const int64_t* ib_off, const int64_t* ib_count, const int64_t* ib_size,
                                        const int64_t* prim, int64_t nsub, double* tan, uint8_t* has) {
  tan_ctx x;
  int64_t k, i;
  x.pos = pos;
  x.uv = uv0;
  x.n = n;
  x.acc = tan;
  for (i = 0; i < 3 * n; i++) tan[i] = 0.0;
  for (k = 0; k < nsub; k++) for_triangles(ibs + ib_off[k], ib_count[k], ib_size[k], prim[k], tan_tri, &x);
  for (i = 0; i < n; i++) has[i] = (tan[3 * i] != 0.0 || tan[3 * i + 1] != 0.0 || tan[3 * i + 2] != 0.0);
  return 0;
}

/* fm3conv.any_perpendicular */
static void any_perpendicular(const double* nn, double* t) {
  static const double axes[2][3] = {{1.0, 0.0, 0.0}, {0.0, 0.0, 1.0}};
  const double up[3] = {0.0, 1.0, 0.0};
  double v[3], c[3];
  int k;
  for (k = 0; k < 2; k++) {
    const double* a = axes[k];
    double d = dot3(a, nn);
    v[0] = a[0] - d * nn[0];
    v[1] = a[1] - d * nn[1];
    v[2] = a[2] - d * nn[2];
    if (norm3(v, t) && fabs(d) < 0.95) return;
  }
  cross3(up, nn, c);
  if (!norm3(c, t)) {
    t[0] = 1.0;
    t[1] = 0.0;
    t[2] = 0.0;
  }
}

/* fm3conv.frame_quaternion: q = (x, y, z, w); t NULL for the Python's None. */
static void frame_quaternion(const double* n_in, const double* t_in, double* q) {
  double nn[3], t[3], b[3], v[3], tr, s;
  double m00, m10, m20, m01, m11, m21, m02, m12, m22;
  int have = 0;
  if (!norm3(n_in, nn)) {
    nn[0] = 0.0;
    nn[1] = 1.0;
    nn[2] = 0.0;
  }
  if (t_in) {
    double d = dot3(t_in, nn);
    v[0] = t_in[0] - d * nn[0];
    v[1] = t_in[1] - d * nn[1];
    v[2] = t_in[2] - d * nn[2];
    have = norm3(v, t);
  }
  if (!have) any_perpendicular(nn, t);
  cross3(t, nn, b);
  m00 = nn[0];
  m10 = nn[1];
  m20 = nn[2];
  m01 = b[0];
  m11 = b[1];
  m21 = b[2];
  m02 = t[0];
  m12 = t[1];
  m22 = t[2];
  tr = m00 + m11 + m22;
  if (tr > 0) {
    s = sqrt(tr + 1.0) * 2;
    q[0] = (m21 - m12) / s;
    q[1] = (m02 - m20) / s;
    q[2] = (m10 - m01) / s;
    q[3] = 0.25 * s;
  } else if (m00 > m11 && m00 > m22) {
    s = sqrt(1.0 + m00 - m11 - m22) * 2;
    q[0] = 0.25 * s;
    q[1] = (m01 + m10) / s;
    q[2] = (m02 + m20) / s;
    q[3] = (m21 - m12) / s;
  } else if (m11 > m22) {
    s = sqrt(1.0 + m11 - m00 - m22) * 2;
    q[0] = (m01 + m10) / s;
    q[1] = 0.25 * s;
    q[2] = (m12 + m21) / s;
    q[3] = (m02 - m20) / s;
  } else {
    s = sqrt(1.0 + m22 - m00 - m11) * 2;
    q[0] = (m02 + m20) / s;
    q[1] = (m12 + m21) / s;
    q[2] = 0.25 * s;
    q[3] = (m10 - m01) / s;
  }
}

/* fm3conv.enc_uv */
static int32_t enc_uv(double u, double off, double scale, int* bad) {
  return scale == 0 ? 0 : u16((u - off) / scale, bad);
}

/* convert_part's vertex loop for one pool: `out` (32n bytes, zeroed here) as FM4's vertices. tan / has: the tangents
 * (has[i] 0: the Python's None); sh: the source pool (stride sh_stride, SH at byte sh_at) or NULL for brakes (an open
 * cosine lobe, c00 and l1); gid[i]: the vertex's UV group (-1 none), gtr: 8 doubles a group. Returns the vertices
 * outside the part's extent, or -1 when a value is not finite (the Python raises there: the caller runs it). */
FM4CARS_API int64_t fm4cars_fm3_encode(int64_t n, const double* pos, const double* uv0, const double* uv1,
                                       const double* nrm, const double* tan, const uint8_t* has, const uint8_t* sh,
                                       int64_t sh_stride, int64_t sh_at, const int32_t* gid, const double* gtr,
                                       double hm, double c00, double l1, uint8_t* out) {
  int64_t i, outside = 0;
  int bad = 0, k;
  memset(out, 0, (size_t)(32 * n));
  for (i = 0; i < n; i++) {
    uint8_t* o = out + 32 * i;
    const double* p = pos + 3 * i;
    double x = p[0], y = p[1], z = p[2], ln, q[4];
    ln = sqrt(x * x + y * y + z * z);
    if (ln > 0) {
      if (ln > hm * 1.0001) outside++;
      put16(o, (uint32_t)(uint16_t)s16(x / ln, &bad));
      put16(o + 2, (uint32_t)(uint16_t)s16(y / ln, &bad));
      put16(o + 4, (uint32_t)(uint16_t)s16(z / ln, &bad));
      put16(o + 6, (uint32_t)(uint16_t)s16(hm ? (1.0 < ln / hm ? 1.0 : ln / hm) : 0.0, &bad));
    }
    if (gid[i] >= 0) {
      const double* tr = gtr + 8 * gid[i];
      put16(o + 8, (uint32_t)enc_uv(uv0[2 * i], tr[0], tr[1], &bad));
      put16(o + 10, (uint32_t)enc_uv(uv0[2 * i + 1], tr[2], tr[3], &bad));
      put16(o + 12, (uint32_t)enc_uv(uv1[2 * i], tr[4], tr[5], &bad));
      put16(o + 14, (uint32_t)enc_uv(uv1[2 * i + 1], tr[6], tr[7], &bad));
    }
    frame_quaternion(nrm + 3 * i, has[i] ? tan + 3 * i : NULL, q);
    for (k = 0; k < 4; k++) put16(o + 16 + 2 * k, (uint32_t)(uint16_t)s16(q[k], &bad));
    if (sh) {
      memcpy(o + 24, sh + i * sh_stride + sh_at, 8);
    } else {
      double nn[3];
      if (!norm3(nrm + 3 * i, nn)) {
        nn[0] = 0.0;
        nn[1] = 1.0;
        nn[2] = 0.0;
      }
      put16(o + 24, (uint32_t)(uint16_t)s16(c00, &bad));
      put16(o + 26, (uint32_t)(uint16_t)s16(-l1 * nn[1], &bad));
      put16(o + 28, (uint32_t)(uint16_t)s16(l1 * nn[2], &bad));
      put16(o + 30, (uint32_t)(uint16_t)s16(-l1 * nn[0], &bad));
    }
    if (bad) return -1;
  }
  return outside;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Collision geometry (hzcar.py: body_points, body_extents, wall_profile / _hull_xz) */

/* hzmodelfix.tris over one subsection: every index of every triangle marked in `used` (n entries). List mode keeps
 * degenerate triangles (the Python yields them), strips skip them. */
static void mark_tris(const uint8_t* ib, int64_t count, int64_t size, int64_t prim, uint8_t* used, int64_t n) {
  int64_t i;
  if (prim == 4) {
    for (i = 0; i + 2 < count; i += 3) {
      int64_t k;
      for (k = 0; k < 3; k++) {
        int64_t v = idx_at(ib, size, i + k);
        if (v < n) used[v] = 1;
      }
    }
    return;
  }
  {
    int64_t run = 0;
    for (i = 0; i < count; i++) {
      int64_t v = idx_at(ib, size, i);
      if (size == 2 ? v == 0xFFFF : (v == 0xFFFFFF || v == 0xFFFFFFFF)) {
        run = 0;
        continue;
      }
      run++;
      if (run >= 3) {
        int64_t x = idx_at(ib, size, i - 2), y = idx_at(ib, size, i - 1), z = v;
        if (x != y && y != z && x != z) {
          if (x < n) used[x] = 1;
          if (y < n) used[y] = 1;
          if (z < n) used[z] = 1;
        }
      }
    }
  }
}

/* body_points for one part: its LOD0 vertices that a LOD0 triangle uses, in index order, as (x, y, -z - frame_z) of
 * hzmodelfix.read_pos (off, hm: hzmodelfix.part_scale). Subsections as fm4cars_uv_tangents takes them (LOD0 only).
 * Writes 3 doubles a point into `out` (room for `count` points); returns the number of points. */
FM4CARS_API int64_t fm4cars_body_points(const uint8_t* pool, int64_t stride, int64_t count, const uint8_t* ibs,
                                        const int64_t* ib_off, const int64_t* ib_count, const int64_t* ib_size,
                                        const int64_t* prim, int64_t nsub, const double* off, double hm,
                                        double frame_z, double* out) {
  uint8_t* used;
  int64_t k, i, m = 0;
  if (count <= 0) return 0;
  used = (uint8_t*)calloc((size_t)count, 1);
  if (!used) return -1;
  for (k = 0; k < nsub; k++) mark_tris(ibs + ib_off[k], ib_count[k], ib_size[k], prim[k], used, count);
  for (i = 0; i < count; i++) {
    const uint8_t* q;
    int16_t q0, q1, q2, q3;
    double s, x, y, z;
    if (!used[i]) continue;
    q = pool + i * stride;
    q0 = (int16_t)be16(q);
    q1 = (int16_t)be16(q + 2);
    q2 = (int16_t)be16(q + 4);
    q3 = (int16_t)be16(q + 6);
    s = q3 / 32767.0 * hm / 32767.0;
    x = off[0] + q0 * s;
    y = off[1] + q1 * s;
    z = off[2] + q2 * s;
    out[3 * m] = x;
    out[3 * m + 1] = y;
    out[3 * m + 2] = -z - frame_z;
    m++;
  }
  free(used);
  return m;
}

/* Python's min(a, b) / max(a, b): the first unless the second is smaller / larger. */
static double pmin(double a, double b) { return b < a ? b : a; }
static double pmax(double a, double b) { return b > a ? b : a; }

typedef struct {
  double key;
  int64_t i;
} keyed;

static int cmp_keyed(const void* x, const void* y) {
  const keyed *a = (const keyed*)x, *b = (const keyed*)y;
  if (a->key < b->key) return -1;
  if (a->key > b->key) return 1;
  return a->i < b->i ? -1 : a->i > b->i;
}

/* body_extents's edge(axis, across, sign) over n points (3 doubles each); full: the extent across. */
static double slab_edge(const double* P, int64_t n, int axis, int across, double sign, double full, double slab) {
  keyed* ks = (keyed*)malloc(sizeof(keyed) * (size_t)n);
  int64_t i, j;
  double best = 0.0;
  int found = 0;
  if (!ks) return NAN;
  for (i = 0; i < n; i++) {
    ks[i].key = floor(P[3 * i + axis] * sign / slab);
    ks[i].i = i;
  }
  qsort(ks, (size_t)n, sizeof(keyed), cmp_keyed);
  /* the slabs from the highest key down, each aggregated over its points in their order */
  for (j = n; j > 0 && !found;) {
    int64_t s = j - 1;
    double key = ks[s].key, lo, hi, top;
    while (s > 0 && ks[s - 1].key == key) s--;
    {
      const double* q = P + 3 * ks[s].i;
      lo = q[across];
      hi = q[across];
      top = q[axis] * sign;
      for (i = s + 1; i < j; i++) {
        const double* r = P + 3 * ks[i].i;
        lo = pmin(lo, r[across]);
        hi = pmax(hi, r[across]);
        top = pmax(top, r[axis] * sign);
      }
    }
    if (hi - lo >= 0.25 * full) {
      best = sign * top;
      found = 1;
    }
    j = s;
  }
  if (!found) {
    double m = P[axis] * sign;
    for (i = 1; i < n; i++) m = pmax(m, P[3 * i + axis] * sign);
    best = sign * m;
  }
  free(ks);
  return best;
}

/* hzcar.body_extents for n > 0 points: out = x, top, front, rear. */
FM4CARS_API int64_t fm4cars_body_extents(const double* P, int64_t n, double slab, double* out) {
  double full[3], mx, a, b;
  int k;
  int64_t i;
  if (n <= 0) return -1;
  for (k = 0; k < 3; k++) {
    double hi = P[k], lo = P[k];
    for (i = 1; i < n; i++) {
      hi = pmax(hi, P[3 * i + k]);
      lo = pmin(lo, P[3 * i + k]);
    }
    full[k] = hi - lo;
  }
  a = slab_edge(P, n, 0, 2, 1.0, full[2], slab);
  b = -slab_edge(P, n, 0, 2, -1.0, full[2], slab);
  mx = pmax(a, b);
  out[0] = mx;
  out[1] = slab_edge(P, n, 1, 0, 1.0, full[0], slab);
  out[2] = slab_edge(P, n, 2, 0, 1.0, full[0], slab);
  out[3] = slab_edge(P, n, 2, 0, -1.0, full[0], slab);
  return 0;
}

static const double* hull_pts;

static int cmp_xzy(const void* x, const void* y) {
  const int64_t ia = *(const int64_t*)x, ib = *(const int64_t*)y;
  const double *a = hull_pts + 3 * ia, *b = hull_pts + 3 * ib;
  if (a[0] < b[0]) return -1;
  if (a[0] > b[0]) return 1;
  if (a[2] < b[2]) return -1;
  if (a[2] > b[2]) return 1;
  if (a[1] < b[1]) return -1;
  if (a[1] > b[1]) return 1;
  return ia < ib ? -1 : ia > ib;
}

static double hull_cross(const double* o, const double* a, const double* b) {
  return (a[0] - o[0]) * (b[2] - o[2]) - (a[2] - o[2]) * (b[0] - o[0]);
}

/* hzcar._hull_xz over the points of `sel` (indices into P, in P's order): the hull's points as indices into P (the
 * first of equal points, as the Python's set keeps), `out` with room for 2 * nsel + 1; returns their number. Not
 * thread-safe (qsort's comparator reads hull_pts): ctypes calls hold the GIL. */
static int64_t hull_xz(const double* P, const int64_t* sel, int64_t nsel, int64_t* tmp, int64_t* out) {
  int64_t i, m = 0, nl = 0, nu = 0, *lower, *upper;
  memcpy(tmp, sel, sizeof(int64_t) * (size_t)nsel);
  hull_pts = P;
  qsort(tmp, (size_t)nsel, sizeof(int64_t), cmp_xzy);
  /* equal points: keep the first in P's order (the sort put it first among them) */
  for (i = 0; i < nsel; i++) {
    if (m > 0) {
      const double *a = P + 3 * tmp[m - 1], *b = P + 3 * tmp[i];
      if (a[0] == b[0] && a[1] == b[1] && a[2] == b[2]) continue;
    }
    tmp[m++] = tmp[i];
  }
  if (m < 3) {
    memcpy(out, tmp, sizeof(int64_t) * (size_t)m);
    return m;
  }
  lower = out;
  upper = out + m + 1;
  for (i = 0; i < m; i++) {
    const double* q = P + 3 * tmp[i];
    while (nl >= 2 && hull_cross(P + 3 * lower[nl - 2], P + 3 * lower[nl - 1], q) <= 0) nl--;
    lower[nl++] = tmp[i];
  }
  for (i = m - 1; i >= 0; i--) {
    const double* q = P + 3 * tmp[i];
    while (nu >= 2 && hull_cross(P + 3 * upper[nu - 2], P + 3 * upper[nu - 1], q) <= 0) nu--;
    upper[nu++] = tmp[i];
  }
  /* lower[:-1] + upper[:-1] */
  memmove(out + nl - 1, upper, sizeof(int64_t) * (size_t)(nu - 1));
  return nl - 1 + nu - 1;
}

static int cmp_double(const void* x, const void* y) {
  double a = *(const double*)x, b = *(const double*)y;
  return a < b ? -1 : a > b;
}

/* hzcar.wall_profile: floor (*floor_out) and, per height (nh of them; NaN: the Python's None, every point), the plan
 * hull of the points at or below floor + height as indices into P: out_hull (room for nh * (2n + 1)), counts in
 * out_count. */
FM4CARS_API int64_t fm4cars_wall_profile(const double* P, int64_t n, const double* heights, int64_t nh,
                                         double* floor_out, int64_t* out_hull, int64_t* out_count) {
  double* ys = (double*)malloc(sizeof(double) * (size_t)(n ? n : 1));
  int64_t *sel = (int64_t*)malloc(sizeof(int64_t) * (size_t)(n ? n : 1)),
          *tmp = (int64_t*)malloc(sizeof(int64_t) * (size_t)(n ? n : 1));
  double fl;
  int64_t i, h;
  if (!ys || !sel || !tmp || n <= 0) {
    free(ys);
    free(sel);
    free(tmp);
    return -1;
  }
  for (i = 0; i < n; i++) ys[i] = P[3 * i + 1];
  qsort(ys, (size_t)n, sizeof(double), cmp_double);
  fl = ys[(int64_t)(0.005 * (double)(n - 1))];
  *floor_out = fl;
  for (h = 0; h < nh; h++) {
    int64_t ns = 0;
    double lim = isnan(heights[h]) ? 0.0 : fl + heights[h];
    for (i = 0; i < n; i++)
      if (isnan(heights[h]) || P[3 * i + 1] <= lim) sel[ns++] = i;
    out_count[h] = hull_xz(P, sel, ns, tmp, out_hull + h * (2 * n + 1));
  }
  free(ys);
  free(sel);
  free(tmp);
  return 0;
}

/* ---------------------------------------------------------------------------------------------------------------
 * kitfix.py: _grid / _nearest (the bumper shade and strip's distance from a bumper) */

typedef struct {
  int64_t n;
  double cell;
  int64_t* key;   /* 3 per point, sorted with the points */
  double* pts;    /* 3 per point */
} grid;

static int cmp_cell(const void* x, const void* y) {
  const int64_t *a = (const int64_t*)x, *b = (const int64_t*)y;
  int k;
  for (k = 0; k < 3; k++) {
    if (a[k] < b[k]) return -1;
    if (a[k] > b[k]) return 1;
  }
  return 0;
}

/* kitfix._grid: the points (3 doubles each) bucketed by floor(coordinate / cell). Returns a handle (0: no memory). */
FM4CARS_API int64_t fm4cars_grid_new(const double* P, int64_t n, double cell) {
  grid* g = (grid*)calloc(1, sizeof(grid));
  int64_t *rec, i;
  if (!g) return 0;
  g->n = n;
  g->cell = cell;
  g->key = (int64_t*)malloc(sizeof(int64_t) * 3 * (size_t)(n ? n : 1));
  g->pts = (double*)malloc(sizeof(double) * 3 * (size_t)(n ? n : 1));
  rec = (int64_t*)malloc(sizeof(int64_t) * 4 * (size_t)(n ? n : 1));
  if (!g->key || !g->pts || !rec) {
    free(g->key);
    free(g->pts);
    free(rec);
    free(g);
    return 0;
  }
  for (i = 0; i < n; i++) {
    rec[4 * i] = (int64_t)floor(P[3 * i] / cell);
    rec[4 * i + 1] = (int64_t)floor(P[3 * i + 1] / cell);
    rec[4 * i + 2] = (int64_t)floor(P[3 * i + 2] / cell);
    rec[4 * i + 3] = i;
  }
  qsort(rec, (size_t)n, sizeof(int64_t) * 4, cmp_cell);
  for (i = 0; i < n; i++) {
    int64_t j = rec[4 * i + 3];
    memcpy(g->key + 3 * i, rec + 4 * i, sizeof(int64_t) * 3);
    memcpy(g->pts + 3 * i, P + 3 * j, sizeof(double) * 3);
  }
  free(rec);
  return (int64_t)(intptr_t)g;
}

FM4CARS_API void fm4cars_grid_free(int64_t h) {
  grid* g = (grid*)(intptr_t)h;
  if (!g) return;
  free(g->key);
  free(g->pts);
  free(g);
}

/* first point of the cell (or -1) */
static int64_t cell_find(const grid* g, const int64_t* c) {
  int64_t lo = 0, hi = g->n;
  while (lo < hi) {
    int64_t mid = lo + (hi - lo) / 2;
    if (cmp_cell(g->key + 3 * mid, c) < 0) lo = mid + 1;
    else hi = mid;
  }
  return lo < g->n && cmp_cell(g->key + 3 * lo, c) == 0 ? lo : -1;
}

/* kitfix._nearest: the distance from (x, y, z) to the nearest grid point in the 27 cells around it, r when none is
 * nearer. The squares as Python's ** 2 (pow), the smallest kept: the order of the scan does not change it. */
FM4CARS_API double fm4cars_grid_nearest(int64_t h, double x, double y, double z, double r) {
  const grid* g = (const grid*)(intptr_t)h;
  int64_t c[3], cx = (int64_t)floor(x / g->cell), cy = (int64_t)floor(y / g->cell), cz = (int64_t)floor(z / g->cell);
  double best = r * r;
  int dx, dy, dz;
  for (dx = -1; dx <= 1; dx++)
    for (dy = -1; dy <= 1; dy++)
      for (dz = -1; dz <= 1; dz++) {
        int64_t i;
        c[0] = cx + dx;
        c[1] = cy + dy;
        c[2] = cz + dz;
        i = cell_find(g, c);
        if (i < 0) continue;
        for (; i < g->n && cmp_cell(g->key + 3 * i, c) == 0; i++) {
          const double* q = g->pts + 3 * i;
          double d = pow(x - q[0], 2.0) + pow(y - q[1], 2.0) + pow(z - q[2], 2.0);
          if (d < best) best = d;
        }
      }
  return sqrt(best);
}

/* ---------------------------------------------------------------------------------------------------------------
 * carbin.py: widen_vertices (28-byte Horizon vertices -> FM4's 32: the last field 4 x s8 -> 4 x s16 by `tbl`, the
 * Python's table of the 256 values) */

FM4CARS_API int64_t fm4cars_widen_vertices(const uint8_t* src, int64_t count, const int64_t* tbl, uint8_t* out) {
  int64_t i;
  int k;
  for (i = 0; i < count; i++) {
    const uint8_t* s = src + 28 * i;
    uint8_t* d = out + 32 * i;
    memcpy(d, s, 24);
    for (k = 0; k < 4; k++) put16(d + 24 + 2 * k, (uint32_t)(uint16_t)(int16_t)tbl[(int8_t)s[24 + k] + 128]);
  }
  return 0;
}

/* ---------------------------------------------------------------------------------------------------------------
 * hzcar_db.py: pi_fit's local linear fits (the estimate and the leave-one-out predictions) */

/* sum() of n > 0 floats as CPython 3.12+ adds them: 0 + the first, then Neumaier's compensated summation. */
static double py_sum(const double* v, int64_t n) {
  double f = 0.0 + v[0], c = 0.0;
  int64_t i;
  for (i = 1; i < n; i++) {
    double x = v[i], t = f + x;
    if (fabs(f) >= fabs(x)) c += (f - t) + x;
    else c += (x - t) + f;
    f = t;
  }
  if (c != 0.0 && isfinite(c)) f += c;
  return f;
}

/* pi_fit's predict(x, pool): pool = the pairs but `skip` (-1: none); near: the k nearest by |px - x|, ties in pool
 * order (Python's stable sort), their indices into `near` (room for k). Returns the prediction; *nn the count. */
static double pi_predict(const double* px, const double* py, int64_t n, int64_t skip, double x, int64_t k,
                         keyed* ks, double* a, double* b, int64_t* near, int64_t* nn) {
  int64_t i, m = 0, j;
  double mx, my, sxx, sxy;
  for (i = 0; i < n; i++) {
    if (i == skip) continue;
    ks[m].key = fabs(px[i] - x);
    ks[m].i = i;
    m++;
  }
  qsort(ks, (size_t)m, sizeof(keyed), cmp_keyed);
  if (m > k) m = k;
  for (j = 0; j < m; j++) {
    near[j] = ks[j].i;
    a[j] = px[ks[j].i];
    b[j] = py[ks[j].i];
  }
  *nn = m;
  mx = py_sum(a, m) / (double)m;
  my = py_sum(b, m) / (double)m;
  {
    double* t = (double*)malloc(sizeof(double) * (size_t)m);
    for (j = 0; j < m; j++) t[j] = pow(a[j] - mx, 2.0);
    sxx = py_sum(t, m);
    for (j = 0; j < m; j++) t[j] = (a[j] - mx) * (b[j] - my);
    sxy = py_sum(t, m);
    free(t);
  }
  return my + (sxx != 0.0 ? sxy / sxx : 0.0) * (x - mx);
}

/* hzcar_db._pi_fit's arithmetic over n > 0 pairs (px: the donor's PI, py: FM4's): *est and the indices of its
 * neighbours (near, room for k; returns their count), loo[i]: the prediction of pair i from the others. */
FM4CARS_API int64_t fm4cars_pi_fit(const double* px, const double* py, int64_t n, double x0, int64_t k, double* est,
                                   int64_t* near, double* loo) {
  keyed* ks = (keyed*)malloc(sizeof(keyed) * (size_t)n);
  double *a = (double*)malloc(sizeof(double) * (size_t)n), *b = (double*)malloc(sizeof(double) * (size_t)n);
  int64_t* tmp = (int64_t*)malloc(sizeof(int64_t) * (size_t)n);
  int64_t nn = 0, i, dummy;
  if (!ks || !a || !b || !tmp || n <= 1 || k < 1) {
    free(ks);
    free(a);
    free(b);
    free(tmp);
    return -1;
  }
  *est = pi_predict(px, py, n, -1, x0, k, ks, a, b, near, &nn);
  for (i = 0; i < n; i++) loo[i] = pi_predict(px, py, n, i, px[i], k, ks, a, b, tmp, &dummy);
  free(ks);
  free(a);
  free(b);
  free(tmp);
  return nn;
}

/* kitfix.op_bumper_strip's local_ref: a grid whose points carry a value (the reference ring's ambient) */
FM4CARS_API int64_t fm4cars_vgrid_new(const double* P, const double* V, int64_t n, double cell) {
  grid* g;
  double* PV = (double*)malloc(sizeof(double) * 4 * (size_t)(n ? n : 1));
  int64_t i, h;
  if (!PV) return 0;
  /* the value rides as a fourth coordinate through fm4cars_grid_new's sort: rebuilt below */
  for (i = 0; i < n; i++) {
    PV[4 * i] = P[3 * i];
    PV[4 * i + 1] = P[3 * i + 1];
    PV[4 * i + 2] = P[3 * i + 2];
    PV[4 * i + 3] = V[i];
  }
  {
    int64_t* rec = (int64_t*)malloc(sizeof(int64_t) * 4 * (size_t)(n ? n : 1));
    g = (grid*)calloc(1, sizeof(grid));
    if (!rec || !g) {
      free(rec);
      free(g);
      free(PV);
      return 0;
    }
    g->n = n;
    g->cell = cell;
    g->key = (int64_t*)malloc(sizeof(int64_t) * 3 * (size_t)(n ? n : 1));
    g->pts = (double*)malloc(sizeof(double) * 4 * (size_t)(n ? n : 1));
    if (!g->key || !g->pts) {
      free(g->key);
      free(g->pts);
      free(g);
      free(rec);
      free(PV);
      return 0;
    }
    for (i = 0; i < n; i++) {
      rec[4 * i] = (int64_t)floor(PV[4 * i] / cell);
      rec[4 * i + 1] = (int64_t)floor(PV[4 * i + 1] / cell);
      rec[4 * i + 2] = (int64_t)floor(PV[4 * i + 2] / cell);
      rec[4 * i + 3] = i;
    }
    qsort(rec, (size_t)n, sizeof(int64_t) * 4, cmp_cell);
    for (i = 0; i < n; i++) {
      int64_t j = rec[4 * i + 3];
      memcpy(g->key + 3 * i, rec + 4 * i, sizeof(int64_t) * 3);
      memcpy(g->pts + 4 * i, PV + 4 * j, sizeof(double) * 4);
    }
    free(rec);
  }
  free(PV);
  h = (int64_t)(intptr_t)g;
  return h;
}

static int cmp_dbl(const void* x, const void* y) {
  double a = *(const double*)x, b = *(const double*)y;
  return a < b ? -1 : a > b;
}

/* local_ref's median: the values of the points in the 27 cells around (x, y, z) whose squared distance (CPython's
 * sum of the three ** 2) is below lim, sorted, the middle one (index len // 2); *found 0 when there are none. */
FM4CARS_API double fm4cars_vgrid_median(int64_t h, double x, double y, double z, double lim, int64_t* found) {
  const grid* g = (const grid*)(intptr_t)h;
  int64_t c[3], cx = (int64_t)floor(x / g->cell), cy = (int64_t)floor(y / g->cell), cz = (int64_t)floor(z / g->cell);
  int64_t cap = 64, m = 0;
  double *vals = (double*)malloc(sizeof(double) * (size_t)cap), r;
  int dx, dy, dz;
  *found = 0;
  if (!vals) return 0.0;
  for (dx = -1; dx <= 1; dx++)
    for (dy = -1; dy <= 1; dy++)
      for (dz = -1; dz <= 1; dz++) {
        int64_t i;
        c[0] = cx + dx;
        c[1] = cy + dy;
        c[2] = cz + dz;
        i = cell_find(g, c);
        if (i < 0) continue;
        for (; i < g->n && cmp_cell(g->key + 3 * i, c) == 0; i++) {
          const double* q = g->pts + 4 * i;
          double t[3];
          t[0] = pow(x - q[0], 2.0);
          t[1] = pow(y - q[1], 2.0);
          t[2] = pow(z - q[2], 2.0);
          if (py_sum(t, 3) < lim) {
            if (m == cap) {
              double* nv = (double*)realloc(vals, sizeof(double) * (size_t)(cap *= 2));
              if (!nv) {
                free(vals);
                return 0.0;
              }
              vals = nv;
            }
            vals[m++] = q[3];
          }
        }
      }
  if (!m) {
    free(vals);
    return 0.0;
  }
  qsort(vals, (size_t)m, sizeof(double), cmp_dbl);
  r = vals[m / 2];
  free(vals);
  *found = 1;
  return r;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Dent words made for a port (dentsynth.py): a vertex pool's per-vertex damage words from its positions
 * alone. dentsynth.word() step for step; frame = (cx, cy, cz, ex, ey, ez, lo_y), seed the crc32 of the MediaName.*/

static double dent_smooth(double a, double b, double x) {
  double t = (x - a) / (b - a);
  if (t < 0.0)
    t = 0.0;
  else if (t > 1.0)
    t = 1.0;
  return t * t * (3.0 - 2.0 * t);
}

static double dent_hash3(int64_t ix, int64_t iy, int64_t iz, uint32_t seed) {
  uint32_t h = ((uint32_t)ix * 0x8DA6B343u) ^ ((uint32_t)iy * 0xD8163841u) ^ ((uint32_t)iz * 0xCB1AB31Fu) ^ seed;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return (double)(h >> 8) / 16777216.0;
}

static double dent_noise(double x, double y, double z, double cell, uint32_t seed) {
  double qx = x / cell, qy = y / cell, qz = z / cell;
  double fx = floor(qx), fy = floor(qy), fz = floor(qz);
  double tx = qx - fx, ty = qy - fy, tz = qz - fz;
  double wx = tx * tx * (3.0 - 2.0 * tx), wy = ty * ty * (3.0 - 2.0 * ty), wz = tz * tz * (3.0 - 2.0 * tz);
  int64_t ix = (int64_t)fx, iy = (int64_t)fy, iz = (int64_t)fz;
  double out = 0.0;
  int dx, dy, dz;
  for (dx = 0; dx < 2; dx++) {
    double ax = dx ? wx : 1.0 - wx;
    for (dy = 0; dy < 2; dy++) {
      double ay = dy ? wy : 1.0 - wy;
      for (dz = 0; dz < 2; dz++) {
        double az = dz ? wz : 1.0 - wz;
        out = out + dent_hash3(ix + dx, iy + dy, iz + dz, seed) * ax * ay * az;
      }
    }
  }
  return out;
}

static int32_t dent_clamp(double v, int32_t lim) {
  double r = nearbyint(v);
  if (r > (double)lim) return lim;
  if (r < (double)-lim) return -lim;
  return (int32_t)r;
}

static uint32_t dent_word(double x, double y, double z, const double* fr, uint32_t seed) {
  double rz = fabs(z - fr[2]) / fr[5];
  double ry = (y - fr[6]) / (2.0 * fr[4]);
  double end = dent_smooth(0.45, 1.0, rz);
  double base = 0.016 + 0.048 * end;
  double roof = dent_smooth(0.55, 0.80, ry) * (1.0 - 0.8 * end) * 0.85;
  double n = 0.7 * dent_noise(x, y, z, 0.34, seed) + 0.3 * dent_noise(x, y, z, 0.34 / 2.1, seed ^ 0x5BD1E995u);
  double depth = base * (1.0 - roof) * dent_smooth(0.40, 0.58, n) * (0.5 + n);
  double ddx, ddy, ddz, L, ux, uy, uz;
  int32_t f0, f1, f2;
  if (depth > 0.15) depth = 0.15;
  ddx = fr[0] - x;
  ddy = fr[1] - y;
  ddz = fr[2] - z;
  L = sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
  if (!(L > 1e-6)) return 0x3FFu;
  f1 = (int32_t)nearbyint(depth / 2.0 * 1023.0);
  if (f1 <= 0) return 0x3FFu;
  ux = ddx / L;
  uy = ddy / L;
  uz = ddz / L;
  if (uy < 0.0) {
    ux = -ux;
    uz = -uz;
    f1 = -f1;
  }
  f0 = dent_clamp(ux * 1023.0, 1023);
  f2 = dent_clamp(uz * 511.0, 511);
  return ((uint32_t)f0 & 0x7FFu) | (((uint32_t)f1 & 0x7FFu) << 11) | (((uint32_t)f2 & 0x3FFu) << 22);
}

/* dentsynth.pool_words: `count` big-endian words into `out` for the pool's vertices (position decode as
 * hzmodelfix.read_pos with off, hm). Returns count. */
FM4CARS_API int64_t fm4cars_dent_synth(const uint8_t* pool, int64_t stride, int64_t count, const double* off,
                                       double hm, const double* frame, int64_t seed, uint8_t* out) {
  int64_t i;
  for (i = 0; i < count; i++) {
    const uint8_t* q = pool + i * stride;
    int16_t q0 = (int16_t)be16(q), q1 = (int16_t)be16(q + 2), q2 = (int16_t)be16(q + 4), q3 = (int16_t)be16(q + 6);
    double s = q3 / 32767.0 * hm / 32767.0;
    uint32_t w = dent_word(off[0] + q0 * s, off[1] + q1 * s, off[2] + q2 * s, frame, (uint32_t)seed);
    out[4 * i] = (uint8_t)(w >> 24);
    out[4 * i + 1] = (uint8_t)(w >> 16);
    out[4 * i + 2] = (uint8_t)(w >> 8);
    out[4 * i + 3] = (uint8_t)w;
  }
  return count;
}
typedef struct {
  int64_t k[3];
  int64_t j;
} dent_key;

static void dent_pos_key(const uint8_t* q, const double* off, double hm, int64_t* k) {
  int16_t q0 = (int16_t)be16(q), q1 = (int16_t)be16(q + 2), q2 = (int16_t)be16(q + 4), q3 = (int16_t)be16(q + 6);
  double s = q3 / 32767.0 * hm / 32767.0;
  k[0] = (int64_t)nearbyint((off[0] + q0 * s) * 1000.0);
  k[1] = (int64_t)nearbyint((off[1] + q1 * s) * 1000.0);
  k[2] = (int64_t)nearbyint((off[2] + q2 * s) * 1000.0);
}

static int dent_key_cmp3(const int64_t* a, const int64_t* b) {
  int t;
  for (t = 0; t < 3; t++)
    if (a[t] != b[t]) return a[t] < b[t] ? -1 : 1;
  return 0;
}

static int dent_key_cmp(const void* x, const void* y) {
  const dent_key *a = (const dent_key*)x, *b = (const dent_key*)y;
  int c = dent_key_cmp3(a->k, b->k);
  if (c) return c;
  return a->j < b->j ? -1 : a->j > b->j;
}

/* dentsynth.copy_words: each vertex of the pool that sits on a reference vertex (1 mm grid; the first such one) takes
 * that one's word in `words` (4 bytes a vertex, in place). Returns the number taken, -1 out of memory. */
FM4CARS_API int64_t fm4cars_dent_copy(const uint8_t* pool, int64_t stride, int64_t count, const double* off, double hm,
                                      const uint8_t* rpool, int64_t rstride, int64_t rcount, const double* roff,
                                      double rhm, const uint8_t* rwords, uint8_t* words) {
  dent_key* t;
  int64_t i, n = 0;
  if (count <= 0 || rcount <= 0) return 0;
  t = (dent_key*)malloc(sizeof(dent_key) * (size_t)rcount);
  if (!t) return -1;
  for (i = 0; i < rcount; i++) {
    dent_pos_key(rpool + i * rstride, roff, rhm, t[i].k);
    t[i].j = i;
  }
  qsort(t, (size_t)rcount, sizeof(dent_key), dent_key_cmp);
  for (i = 0; i < count; i++) {
    int64_t k[3], lo = 0, hi = rcount;
    dent_pos_key(pool + i * stride, off, hm, k);
    while (lo < hi) { /* the first entry not below k */
      int64_t mid = lo + (hi - lo) / 2;
      if (dent_key_cmp3(t[mid].k, k) < 0)
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo < rcount && dent_key_cmp3(t[lo].k, k) == 0) {
      memcpy(words + 4 * i, rwords + 4 * t[lo].j, 4);
      n++;
    }
  }
  free(t);
  return n;
}
/* dentsynth.frame's box: lo / hi (box[0..2], box[3..5]) widened by every vertex of the pool (position decode as
 * fm4cars_dent_synth); a coordinate replaces the bound only when strictly beyond it. Returns count. */
FM4CARS_API int64_t fm4cars_dent_box(const uint8_t* pool, int64_t stride, int64_t count, const double* off, double hm,
                                     double* box) {
  int64_t i;
  int k;
  for (i = 0; i < count; i++) {
    const uint8_t* q = pool + i * stride;
    int16_t q0 = (int16_t)be16(q), q1 = (int16_t)be16(q + 2), q2 = (int16_t)be16(q + 4), q3 = (int16_t)be16(q + 6);
    double s = q3 / 32767.0 * hm / 32767.0;
    double v[3];
    v[0] = off[0] + q0 * s;
    v[1] = off[1] + q1 * s;
    v[2] = off[2] + q2 * s;
    for (k = 0; k < 3; k++) {
      if (v[k] < box[k]) box[k] = v[k];
      if (v[k] > box[3 + k]) box[3 + k] = v[k];
    }
  }
  return count;
}
/* hzcar._dark_clear_texel: the first 4 x 4 block (row-major over 4-aligned blocks) of an RGBA picture whose 16 texels
 * all have alpha 0 and no channel above `dark`. Writes its corner to xy; returns 1, or 0 when there is none. */
FM4CARS_API int64_t fm4cars_dark_block(const uint8_t* px, int64_t w, int64_t h, int64_t dark, int64_t* xy) {
  int64_t x, y, xx, yy;
  for (y = 0; y + 3 < h; y += 4)
    for (x = 0; x + 3 < w; x += 4) {
      int ok = 1;
      for (yy = y; ok && yy < y + 4; yy++)
        for (xx = x; xx < x + 4; xx++) {
          const uint8_t* o = px + 4 * (yy * w + xx);
          if (o[3] || o[0] > dark || o[1] > dark || o[2] > dark) {
            ok = 0;
            break;
          }
        }
      if (ok) {
        xy[0] = x;
        xy[1] = y;
        return 1;
      }
    }
  return 0;
}