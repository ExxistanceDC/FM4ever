/* fm4track: the track importers' slow inner loops as C, in the small C library fm4native (with fm4lzx.c and
 * fm4arcade.c), for FM4ever Setup's track builds (scripts\tracks\fm1env.py, fm3env.py, fm3cut.py).
 * The Python calls these through ctypes (scripts\data\track_native.py) when the library is there and keeps its
 * own loops as the fallback and the reference; each function gives exactly the bytes of the Python it replaces.
 *
 * Floating point (the rays, the DXT1 encoder): every expression is the numpy one, operation for operation and in
 * numpy's order of summation, IEEE doubles without fused multiply-adds; checked against numpy on every call of a
 * full build of each track (FM4_TRACK_CHECK=1) and on random input (track_native.py selftest):
 *   - fm4track_ray_first: fm1env._ray_first / _ray_hit (the first triangle hit along each ray);
 *   - fm4track_encode_color_blocks: homespace_floor.encode_color_blocks (BC1 blocks by the principal axis);
 *   - fm4track_encode_dxt1a_holes: fm1env.encode_dxt1a's blocks with a transparent texel;
 *   - fm4track_open_behind: fm1env.backing_depths' first pass (a ray inward from each facade triangle);
 *   - fm4track_point_tri_dist: fm1env._point_tri_dist; fm4track_tangents: rmb_convert.tangents;
 *   - fm4track_fill_unused: fm1env.fill_unused; fm4track_mip_step: a level of homespace_floor.mip_chain;
 *   - fm4track_occ_new / fm4track_road_rays: fm1env.road_rays (the street's sun map and its straight-up rule, over a grid of
 *     the occluders made once a build);
 *   - fm4track_shade_at: fm1env.road_parts' shade_at (the sun map's value at the street's points, six nearest);
 *   - fm4track_bake_heights / _bake_ids / _bake_blur / _bake_reach: fm1env.road_bake_pieces' grids (the street's heights, the
 *     triangle under each texel, the blur, the depth under a roof).
 * The rest is integer work, so the C and the Python agree by construction:
 *   - fm4track_pvs_lookahead: fm3env.pvs_lookahead's sections; fm4track_pvs_models: fm3track.Pvs's model records;
 *   - fm4track_place_insts: fm1env.place_records / place_boxes (placed instance records: the halves rounded as numpy's,
 *     ties to even; the boxes' sums left to right);
 *   - fm4track_fm1_decode_dxt / fm4track_fm1_mismatch: fm1track.decode_dxt (FM1's DXT1 / DXT5 levels, the
 *     colours expanded as v * 255 / 31) and fm1track._mip_mismatch (how far level 1 is from a box average of
 *     level 0: the sum and the count, the caller divides);
 *   - fm4track_xds_decode_blocks: xds.decode_blocks (DXT1 / DXT3 / DXT5 / DXN / DXT5A / DXT3A blocks, the
 *     colours expanded by bit replication, the Xenos way);
 *   - fm4track_tile_into / fm4track_untile: xds.tile_into / xds.untile (a level's linear blocks in and out of
 *     the Xenos 2D tiling, in the runs of up to 16 bytes the Python copies);
 *   - fm4track_tile_blocks / fm4track_untile_blocks: the block-by-block loops of homespace_floor.write_bix and
 *     homespace_floor._level_blocks (a mip level at a block offset inside a tiled level).
 * A Python slice that runs past the end of its buffer shortens or grows the buffer instead of failing; the
 * functions here check every copy first and return -1 without touching anything when one would, and the
 * caller then runs its Python, so such a case keeps the Python's behaviour too.
 *
 * Plain portable C99: no Python headers, no platform APIs. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define FM4TRACK_API __declspec(dllexport)
#else
#define FM4TRACK_API __attribute__((visibility("default")))
#endif

/* The interface version: track_native.py checks it before use. */
#define FM4TRACK_VERSION 7

FM4TRACK_API int fm4track_version(void) { return FM4TRACK_VERSION; }

/* -- rays against triangles (fm1env._ray_first, _ray_hit) -------------------------------------------------- */
/* Floating point from here on: each expression is the numpy one, operation for operation, in its order (numpy's
 * cross product a1 * b2 - a2 * b1 ...; a sum of three along an axis left to right), IEEE doubles, no fused
 * multiply-adds (FP_CONTRACT off here, -ffp-contract=off in the build), so every result rounds as numpy's does. */
#pragma STDC FP_CONTRACT OFF

/* For each ray (origin o[r], the one direction dv), its first triangle hit beyond tmin (the Moller-Trumbore test
 * of _ray_first): t_out[r] the distance (+inf when none), j_out[r] (when not NULL) the triangle, the first of equal
 * distances, -1 when none. Triangles: corner v0[k], edges e1[k], e2[k] (3 doubles each). */
FM4TRACK_API int fm4track_ray_first(const double* o, int64_t nrays, const double* dv, const double* v0, const double* e1,
                                    const double* e2, int64_t ntris, double tmin, double* t_out, int64_t* j_out) {
  double* hf = NULL; /* per triangle: h (3), f, ok */
  int64_t r, k;
  const double inf = INFINITY;
  if (ntris > 0) {
    hf = (double*)malloc((size_t)ntris * 5 * sizeof(double));
    if (!hf) return -2;
  }
  for (k = 0; k < ntris; ++k) {
    const double* b = e2 + 3 * k;
    const double* c = e1 + 3 * k;
    double* q = hf + 5 * k;
    double a;
    q[0] = dv[1] * b[2] - dv[2] * b[1]; /* np.cross(dv, e2) */
    q[1] = dv[2] * b[0] - dv[0] * b[2];
    q[2] = dv[0] * b[1] - dv[1] * b[0];
    a = c[0] * q[0] + c[1] * q[1] + c[2] * q[2]; /* (e1 * h).sum(1) */
    q[4] = fabs(a) > 1e-9 ? 1.0 : 0.0;
    q[3] = q[4] != 0.0 ? 1.0 / a : 0.0;
  }
  for (r = 0; r < nrays; ++r) {
    const double* org = o + 3 * r;
    double best = inf;
    int64_t bj = -1;
    for (k = 0; k < ntris; ++k) {
      const double* p = v0 + 3 * k;
      const double* c = e1 + 3 * k;
      const double* b = e2 + 3 * k;
      const double* h = hf + 5 * k;
      double s0, s1, s2, u, v, t, q0, q1, q2;
      if (h[4] == 0.0) continue;
      s0 = org[0] - p[0];
      s1 = org[1] - p[1];
      s2 = org[2] - p[2];
      u = h[3] * (s0 * h[0] + s1 * h[1] + s2 * h[2]);
      q0 = s1 * c[2] - s2 * c[1]; /* np.cross(s, e1) */
      q1 = s2 * c[0] - s0 * c[2];
      q2 = s0 * c[1] - s1 * c[0];
      v = h[3] * (q0 * dv[0] + q1 * dv[1] + q2 * dv[2]);
      t = h[3] * (b[0] * q0 + b[1] * q1 + b[2] * q2);
      if (u >= 0 && v >= 0 && u + v <= 1 && t > tmin && t < best) {
        best = t;
        bj = k;
      }
    }
    t_out[r] = best;
    if (j_out) j_out[r] = bj;
  }
  free(hf);
  return 0;
}

/* fm1env.backing_depths' first pass (its open_behind over each triangle `todo` marks): from the triangle's centre
 * ctr[k] inward (-dn[k]), the first hit beyond tmin among the opaque triangles (op) facing the ray ((nn . dv) < 0):
 * room[k] the distance (+inf when none), seen[k] = room[k] > near. Triangles not marked keep room +inf, seen 0. */
FM4TRACK_API int fm4track_open_behind(const double* ctr, const double* dn, const uint8_t* todo, int64_t m, const double* nn,
                                      const uint8_t* op, const double* v0, const double* e1, const double* e2, int64_t ntris,
                                      double tmin, double near_, double* room, uint8_t* seen) {
  int64_t k, j;
  for (k = 0; k < m; ++k) {
    const double dv[3] = {-dn[3 * k], -dn[3 * k + 1], -dn[3 * k + 2]};
    const double* org = ctr + 3 * k;
    double best = INFINITY;
    room[k] = INFINITY;
    seen[k] = 0;
    if (!todo[k]) continue;
    for (j = 0; j < ntris; ++j) {
      const double* f = nn + 3 * j;
      const double* p = v0 + 3 * j;
      const double* c = e1 + 3 * j;
      const double* b = e2 + 3 * j;
      double h0, h1, h2, a, inv, s0, s1, s2, u, v, t, q0, q1, q2;
      if (!op[j] || !(f[0] * dv[0] + f[1] * dv[1] + f[2] * dv[2] < 0)) continue;
      h0 = dv[1] * b[2] - dv[2] * b[1]; /* the ray test of fm4track_ray_first, in its order */
      h1 = dv[2] * b[0] - dv[0] * b[2];
      h2 = dv[0] * b[1] - dv[1] * b[0];
      a = c[0] * h0 + c[1] * h1 + c[2] * h2;
      if (!(fabs(a) > 1e-9)) continue;
      inv = 1.0 / a;
      s0 = org[0] - p[0];
      s1 = org[1] - p[1];
      s2 = org[2] - p[2];
      u = inv * (s0 * h0 + s1 * h1 + s2 * h2);
      q0 = s1 * c[2] - s2 * c[1];
      q1 = s2 * c[0] - s0 * c[2];
      q2 = s0 * c[1] - s1 * c[0];
      v = inv * (q0 * dv[0] + q1 * dv[1] + q2 * dv[2]);
      t = inv * (b[0] * q0 + b[1] * q1 + b[2] * q2);
      if (u >= 0 && v >= 0 && u + v <= 1 && t > tmin && t < best) best = t;
    }
    room[k] = best;
    seen[k] = best > near_;
  }
  return 0;
}

/* -- point to triangle (fm1env._point_tri_dist) ------------------------------------------------------------ */

static void cross3(const double* a, const double* b, double* o) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}

static double dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* For each point P[k], the distance to the nearest triangle (A, B, C) whose plane projection holds it (+inf if none).
 * Triangles with a normal of length 1e-9 or less are left out, as the Python leaves them. */
FM4TRACK_API int fm4track_point_tri_dist(const double* P, int64_t np_, const double* A, const double* B, const double* C,
                                         int64_t nt, double* out) {
  double* tri = NULL; /* per kept triangle: A, B, C, n, nn (15 doubles) */
  int64_t k, j, m = 0;
  if (nt > 0) {
    tri = (double*)malloc((size_t)nt * 15 * sizeof(double));
    if (!tri) return -2;
  }
  for (j = 0; j < nt; ++j) {
    double u[3], w[3], n[3], nl;
    int i;
    for (i = 0; i < 3; ++i) {
      u[i] = B[3 * j + i] - A[3 * j + i];
      w[i] = C[3 * j + i] - A[3 * j + i];
    }
    cross3(u, w, n);
    nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(nl > 1e-9)) continue;
    for (i = 0; i < 3; ++i) {
      tri[15 * m + i] = A[3 * j + i];
      tri[15 * m + 3 + i] = B[3 * j + i];
      tri[15 * m + 6 + i] = C[3 * j + i];
      tri[15 * m + 9 + i] = n[i];
      tri[15 * m + 12 + i] = n[i] / nl;
    }
    ++m;
  }
  for (k = 0; k < np_; ++k) {
    const double* p = P + 3 * k;
    double best = INFINITY;
    int nan_ = 0;
    for (j = 0; j < m; ++j) {
      const double *a = tri + 15 * j, *b = a + 3, *c = a + 6, *n = a + 9, *nn = a + 12;
      double pa[3], q[3], x[3], y[3], cr[3], d, w0, w1, w2, ad;
      int i;
      for (i = 0; i < 3; ++i) pa[i] = p[i] - a[i];
      d = pa[0] * nn[0] + pa[1] * nn[1] + pa[2] * nn[2];
      for (i = 0; i < 3; ++i) q[i] = p[i] - d * nn[i];
      for (i = 0; i < 3; ++i) {
        x[i] = c[i] - b[i];
        y[i] = q[i] - b[i];
      }
      cross3(x, y, cr);
      w0 = dot3(cr, n);
      for (i = 0; i < 3; ++i) {
        x[i] = a[i] - c[i];
        y[i] = q[i] - c[i];
      }
      cross3(x, y, cr);
      w1 = dot3(cr, n);
      for (i = 0; i < 3; ++i) {
        x[i] = b[i] - a[i];
        y[i] = q[i] - a[i];
      }
      cross3(x, y, cr);
      w2 = dot3(cr, n);
      if (w0 >= -1e-6 && w1 >= -1e-6 && w2 >= -1e-6) {
        ad = fabs(d);
        if (ad != ad) {
          nan_ = 1; /* np.min keeps a NaN */
        } else if (ad < best) {
          best = ad;
        }
      }
    }
    out[k] = nan_ ? NAN : best;
  }
  free(tri);
  return 0;
}

/* -- the tangent frame (rmb_convert.tangents) ------------------------------------------------------------------ */

/* T and B (n x 3) of positions, normals (n x 3), uv (n x 2) and triangles (ntri x 3 vertex numbers): each triangle's
 * dP/du and dP/dv added to its corners in order, then made orthogonal to the normal and unit length, with the
 * Python's fallbacks (nrm x z, and nrm x that). -1 on a vertex number out of range (the Python then runs). */
FM4TRACK_API int fm4track_tangents(const double* pos, const double* nrm, const double* uv, int64_t n, const int64_t* tris,
                                   int64_t ntri, double* T, double* B) {
  int64_t t, k;
  int i;
  for (t = 0; t < 3 * ntri; ++t)
    if (tris[t] < 0 || tris[t] >= n) return -1;
  for (k = 0; k < 3 * n; ++k) T[k] = B[k] = 0.0;
  for (t = 0; t < ntri; ++t) {
    const int64_t a = tris[3 * t], b = tris[3 * t + 1], c = tris[3 * t + 2];
    const int64_t corner[3] = {a, b, c};
    double e1[3], e2[3], d1[2], d2[2], det, tv[3], bv[3];
    int q;
    for (i = 0; i < 3; ++i) {
      e1[i] = pos[3 * b + i] - pos[3 * a + i];
      e2[i] = pos[3 * c + i] - pos[3 * a + i];
    }
    for (i = 0; i < 2; ++i) {
      d1[i] = uv[2 * b + i] - uv[2 * a + i];
      d2[i] = uv[2 * c + i] - uv[2 * a + i];
    }
    det = d1[0] * d2[1] - d2[0] * d1[1];
    if (fabs(det) < 1e-12) continue;
    for (i = 0; i < 3; ++i) {
      tv[i] = (e1[i] * d2[1] - e2[i] * d1[1]) / det;
      bv[i] = (e2[i] * d1[0] - e1[i] * d2[0]) / det;
    }
    for (q = 0; q < 3; ++q) {
      for (i = 0; i < 3; ++i) {
        T[3 * corner[q] + i] += tv[i];
        B[3 * corner[q] + i] += bv[i];
      }
    }
  }
  for (k = 0; k < n; ++k) {
    const double* nr = nrm + 3 * k;
    const double z[3] = {0.0, 0.0, 1.0};
    double fb[3], fb2[3], fl, *V[2], *F[2];
    int s;
    cross3(nr, z, fb); /* np.cross(nrm, [0, 0, 1]), every product as numpy has it */
    fl = sqrt(fb[0] * fb[0] + fb[1] * fb[1] + fb[2] * fb[2]);
    fl = (fl != fl) ? fl : (fl > 1e-9 ? fl : 1e-9); /* np.maximum keeps a NaN */
    for (i = 0; i < 3; ++i) fb[i] = fb[i] / fl;
    cross3(nr, fb, fb2);
    V[0] = T + 3 * k;
    V[1] = B + 3 * k;
    F[0] = fb;
    F[1] = fb2;
    for (s = 0; s < 2; ++s) { /* ortho(v, fallback) */
      double* v = V[s];
      const double d = v[0] * nr[0] + v[1] * nr[1] + v[2] * nr[2];
      double w[3], wl, m;
      for (i = 0; i < 3; ++i) w[i] = v[i] - nr[i] * d;
      wl = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
      m = (wl != wl) ? wl : (wl > 1e-9 ? wl : 1e-9);
      for (i = 0; i < 3; ++i) v[i] = wl > 1e-9 ? w[i] / m : F[s][i];
    }
  }
  return 0;
}

/* -- pictures (fm1env.fill_unused, homespace_floor.mip_chain) ------------------------------------------------- */

/* fm1env.fill_unused: an h x w picture of c doubles a texel (img), the texels outside `cover` filled from the covered
 * ones outward, round by round (each texel the mean of its covered 4-neighbours, wrapping, in the order up, down,
 * left, right), at most `rounds` rounds; whatever is left gets the covered texels' mean (summed in row order: numpy's
 * order for two or more channels; for one it sums pairwise, so the caller keeps that case in numpy). */
FM4TRACK_API int fm4track_fill_unused(const double* img, const uint8_t* cover, int64_t h, int64_t w, int64_t c, int rounds,
                                      double* out) {
  const int64_t n = h * w;
  uint8_t *have, *grow;
  double* acc;
  int64_t i, y, x, k, cnt = 0;
  int r, d;
  static const int dirs[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
  memcpy(out, img, (size_t)(n * c) * sizeof(double));
  for (i = 0; i < n; ++i) cnt += cover[i] != 0;
  if (!cnt) return 0;
  have = (uint8_t*)malloc((size_t)n);
  grow = (uint8_t*)malloc((size_t)n);
  acc = (double*)malloc((size_t)(n * c) * sizeof(double));
  if (!have || !grow || !acc) {
    free(have);
    free(grow);
    free(acc);
    return -2;
  }
  for (i = 0; i < n; ++i) have[i] = cover[i] != 0;
  for (r = 0; r < rounds; ++r) {
    int64_t left = 0;
    for (i = 0; i < n; ++i) left += !have[i];
    if (!left) break;
    for (y = 0; y < h; ++y) {
      for (x = 0; x < w; ++x) {
        const int64_t p = y * w + x;
        double nn = 0.0;
        for (k = 0; k < c; ++k) acc[p * c + k] = 0.0;
        for (d = 0; d < 4; ++d) { /* np.roll(np.roll(a, dy, 0), dx, 1)[y, x] = a[(y - dy) % h, (x - dx) % w] */
          const int64_t ys = ((y - dirs[d][0]) % h + h) % h, xs = ((x - dirs[d][1]) % w + w) % w;
          const int64_t q = ys * w + xs;
          const double hv = have[q] ? 1.0 : 0.0;
          for (k = 0; k < c; ++k) acc[p * c + k] += out[q * c + k] * hv;
          nn += hv;
        }
        grow[p] = !have[p] && nn > 0;
        if (grow[p])
          for (k = 0; k < c; ++k) acc[p * c + k] = acc[p * c + k] / nn;
      }
    }
    for (i = 0; i < n; ++i) {
      if (!grow[i]) continue;
      for (k = 0; k < c; ++k) out[i * c + k] = acc[i * c + k];
      have[i] = 1;
    }
  }
  {
    double mean[16];
    int64_t first = 1;
    if (c > 16) {
      free(have);
      free(grow);
      free(acc);
      return -1;
    }
    for (i = 0; i < n; ++i) { /* img[cover].mean(0): summed row by row, then divided by the count */
      if (!cover[i]) continue;
      for (k = 0; k < c; ++k) mean[k] = first ? img[i * c + k] : mean[k] + img[i * c + k];
      first = 0;
    }
    for (k = 0; k < c; ++k) mean[k] = mean[k] / (double)cnt;
    for (i = 0; i < n; ++i)
      if (!have[i])
        for (k = 0; k < c; ++k) out[i * c + k] = mean[k];
  }
  free(have);
  free(grow);
  free(acc);
  return 0;
}

/* One level of homespace_floor.mip_chain: an h x w picture of c doubles a texel halved as 0.5 * (a + b), rows first
 * (when h > 1), then columns (when w > 1); h and w even or 1. out: max(1, h / 2) x max(1, w / 2) texels. */
FM4TRACK_API int fm4track_mip_step(const double* p, int64_t h, int64_t w, int64_t c, double* tmp, double* out) {
  const int64_t h2 = h > 1 ? h / 2 : 1, w2 = w > 1 ? w / 2 : 1;
  int64_t y, x, k;
  if ((h > 1 && h % 2) || (w > 1 && w % 2) || h < 1 || w < 1) return -1;
  for (y = 0; y < h2; ++y)
    for (x = 0; x < w; ++x)
      for (k = 0; k < c; ++k)
        tmp[(y * w + x) * c + k] = h > 1 ? 0.5 * (p[(2 * y * w + x) * c + k] + p[((2 * y + 1) * w + x) * c + k]) : p[(y * w + x) * c + k];
  for (y = 0; y < h2; ++y)
    for (x = 0; x < w2; ++x)
      for (k = 0; k < c; ++k)
        out[(y * w2 + x) * c + k] = w > 1 ? 0.5 * (tmp[(y * w + 2 * x) * c + k] + tmp[(y * w + 2 * x + 1) * c + k]) : tmp[(y * w + x) * c + k];
  return 0;
}

/* -- FM3's visibility look-ahead (fm3env.pvs_lookahead) ---------------------------------------------------------- */

/* A small open-addressing map of u32 keys to a byte (a set when the byte is unused). */
typedef struct {
  uint32_t* key;
  uint8_t* val;
  uint8_t* used;
  size_t mask;
} U32Map;

static int map_new(U32Map* m, size_t n) {
  size_t cap = 16;
  while (cap < 2 * n + 1) cap <<= 1;
  m->key = (uint32_t*)malloc(cap * sizeof(uint32_t));
  m->val = (uint8_t*)malloc(cap);
  m->used = (uint8_t*)calloc(cap, 1);
  m->mask = cap - 1;
  return m->key && m->val && m->used ? 0 : -2;
}
static void map_free(U32Map* m) {
  free(m->key);
  free(m->val);
  free(m->used);
}
static size_t map_at(const U32Map* m, uint32_t k) {
  size_t h = (size_t)(k * 2654435761u) & m->mask;
  while (m->used[h] && m->key[h] != k) h = (h + 1) & m->mask;
  return h;
}
static void map_put(U32Map* m, uint32_t k, uint8_t v) {
  const size_t h = map_at(m, k);
  m->used[h] = 1;
  m->key[h] = k;
  m->val[h] = v;
}
static int map_get(const U32Map* m, uint32_t k, uint8_t* v) {
  const size_t h = map_at(m, k);
  if (!m->used[h]) return 0;
  if (v) *v = m->val[h];
  return 1;
}

/* The sections' look-ahead of fm3env.pvs_lookahead: for section j, the "big" instances (big[i]) the k sections before
 * and after it list (nearest first; (j + q) % n, then (j - q) % n), added after its own (extra) within the model and
 * instance caps, and the texture slots of their models that the listing section streams (with that section's flag,
 * the last of a slot listed twice), within the streamed-bytes cap. Sections: a (instances), b (models), c (slots),
 * f (flags), as offsets into flat arrays. Out per section: extra instances, added slots and flags, its streamed total.
 * -1 on an instance or model number out of range (the Python then runs, and raises), -3 when an output is full. */
FM4TRACK_API int fm4track_pvs_lookahead(int64_t n, const int64_t* a_off, const uint16_t* a_all, const int64_t* b_off,
                                        const uint16_t* b_all, const int64_t* c_off, const uint32_t* c_all,
                                        const uint8_t* f_all, int64_t ni, const uint16_t* inst_model, const uint8_t* big,
                                        int64_t nm, const int64_t* mt_off, const uint32_t* mt_all, int64_t nt,
                                        const int64_t* size_of, int has_cap, double cap, int k, int64_t max_models,
                                        int64_t max_inst, int64_t* extra_off, uint16_t* extra_all, int64_t extra_cap,
                                        int64_t* add_off, uint32_t* add_c, uint8_t* add_f, int64_t add_cap,
                                        int64_t* tot_out) {
  U32Map* flags = NULL;
  U32Map cset = {NULL, NULL, NULL, 0};
  uint8_t *have = NULL, *models = NULL;
  int64_t j, q, x, ne = 0, na = 0, total_c = 0, max_c = 0;
  int rc = 0;
  if (n <= 0) {
    extra_off[0] = add_off[0] = 0;
    return 0;
  }
  for (j = 0; j < n; ++j) {
    const int64_t lc = c_off[j + 1] - c_off[j];
    total_c += lc;
    if (lc > max_c) max_c = lc;
    for (x = a_off[j]; x < a_off[j + 1]; ++x)
      if (a_all[x] >= ni) return -1;
  }
  flags = (U32Map*)calloc((size_t)n, sizeof(U32Map));
  have = (uint8_t*)malloc(65536);
  models = (uint8_t*)malloc(65536);
  if (!flags || !have || !models || map_new(&cset, (size_t)(max_c + total_c))) {
    rc = -2;
    goto done;
  }
  for (j = 0; j < n; ++j) { /* dict(zip(c, f)): the last flag of a slot listed twice */
    if (map_new(&flags[j], (size_t)(c_off[j + 1] - c_off[j]))) {
      rc = -2;
      goto done;
    }
    for (x = c_off[j]; x < c_off[j + 1]; ++x) map_put(&flags[j], c_all[x], f_all[x]);
  }
  extra_off[0] = add_off[0] = 0;
  for (j = 0; j < n; ++j) {
    const int64_t la = a_off[j + 1] - a_off[j];
    int64_t tot = 0, nmodels = 0, nextra = 0;
    memset(have, 0, 65536);
    memset(models, 0, 65536);
    memset(cset.used, 0, cset.mask + 1);
    for (x = a_off[j]; x < a_off[j + 1]; ++x) have[a_all[x]] = 1;
    for (x = c_off[j]; x < c_off[j + 1]; ++x) {
      const uint32_t t = c_all[x];
      map_put(&cset, t, 0);
      tot += (int64_t)t < nt ? size_of[t] : 0;
    }
    for (x = b_off[j]; x < b_off[j + 1]; ++x) {
      if (!models[b_all[x]]) ++nmodels;
      models[b_all[x]] = 1;
    }
    for (q = 1; q <= k; ++q) {
      const int64_t pair[2] = {(j + q) % n, ((j - q) % n + n) % n};
      int s;
      for (s = 0; s < 2; ++s) {
        const int64_t jj = pair[s];
        for (x = a_off[jj]; x < a_off[jj + 1]; ++x) {
          const uint16_t i = a_all[x];
          const uint16_t m = inst_model[i];
          if (!big[i]) continue;
          if (!have[i]) {
            if (!models[m] && nmodels >= max_models) continue;
            if (la + nextra >= max_inst) continue;
            have[i] = 1;
            if (ne >= extra_cap) {
              rc = -3;
              goto done;
            }
            extra_all[ne++] = i;
            ++nextra;
            if (!models[m]) ++nmodels;
            models[m] = 1;
          }
          if ((int64_t)m < nm) {
            int64_t y;
            for (y = mt_off[m]; y < mt_off[m + 1]; ++y) {
              const uint32_t t = mt_all[y];
              uint8_t fl;
              int64_t sz;
              if (map_get(&cset, t, NULL) || !map_get(&flags[jj], t, &fl)) continue;
              sz = (int64_t)t < nt ? size_of[t] : 0;
              if (has_cap && (double)(tot + sz) > cap) continue;
              map_put(&cset, t, 0);
              if (na >= add_cap) {
                rc = -3;
                goto done;
              }
              add_c[na] = t;
              add_f[na] = fl;
              ++na;
              tot += sz;
            }
          }
        }
      }
    }
    extra_off[j + 1] = ne;
    add_off[j + 1] = na;
    tot_out[j] = tot;
  }
done:
  if (flags) {
    for (j = 0; j < n; ++j)
      if (flags[j].used) map_free(&flags[j]);
    free(flags);
  }
  if (cset.used) map_free(&cset);
  free(have);
  free(models);
  return rc;
}

/* -- FM4's visibility file, its model records (fm3track.Pvs) ------------------------------------------------------- */

static uint32_t be32(const uint8_t* p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}
static double be_f32(const uint8_t* p) {
  const uint32_t u = be32(p);
  float f;
  memcpy(&f, &u, sizeof(f));
  return (double)f; /* as struct.unpack(">f") gives it */
}

/* fm3track.Pvs's model records from offset `at` (just past their count): nm x (vec<u32> textures, vec<u32> others,
 * 16 floats, 4 floats). Out: each model's two counts, the values one after another (vals: at most vcap), the floats as
 * doubles (mats: nm x 16, exts: nm x 4) and the offset past the last record. -1 if the data ends first. */
FM4TRACK_API int fm4track_pvs_models(const uint8_t* d, size_t len, int64_t at, int64_t nm, int64_t* counts, uint32_t* vals,
                                     int64_t vcap, double* mats, double* exts, int64_t* end) {
  size_t o = (size_t)at;
  int64_t m, nv = 0;
  int s, i;
  if (at < 0) return -1;
  for (m = 0; m < nm; ++m) {
    for (s = 0; s < 2; ++s) {
      uint32_t n, x;
      if (o + 4 > len) return -1;
      n = be32(d + o);
      o += 4;
      if ((uint64_t)n * 4 > len - o || nv + (int64_t)n > vcap) return -1;
      counts[2 * m + s] = n;
      for (x = 0; x < n; ++x) vals[nv++] = be32(d + o + 4 * (size_t)x);
      o += 4 * (size_t)n;
    }
    if (o + 80 > len) return -1;
    for (i = 0; i < 16; ++i) mats[16 * m + i] = be_f32(d + o + 4 * i);
    for (i = 0; i < 4; ++i) exts[4 * m + i] = be_f32(d + o + 64 + 4 * i);
    o += 80;
  }
  *end = (int64_t)o;
  return 0;
}

/* -- placed instances (fm1env.place_records / place_boxes) ------------------------------------------------- */
/* x shifted right by sh bits, rounded to nearest, ties to even (x < 2^54). */
static uint64_t shr_rne(uint64_t x, int sh) {
  uint64_t q, r, half;
  if (sh <= 0) return x << -sh;
  if (sh > 56) return 0;
  q = x >> sh;
  r = x & ((1ull << sh) - 1);
  half = 1ull << (sh - 1);
  if (r > half || (r == half && (q & 1))) ++q;
  return q;
}

/* The IEEE half nearest a double, ties to even (numpy's astype(np.float16)); overflow to infinity. NaN: the quiet NaN
 * 0x7e00 with the sign. */
static uint16_t f64_half(double v) {
  uint64_t b, m;
  uint16_t s;
  int e;
  memcpy(&b, &v, sizeof b);
  s = (uint16_t)((b >> 48) & 0x8000u);
  e = (int)((b >> 52) & 0x7FF);
  m = b & 0xFFFFFFFFFFFFFull;
  if (e == 0x7FF) return (uint16_t)(s | (m ? 0x7E00u : 0x7C00u));
  if (e == 0) return s; /* a double subnormal: far under the half's smallest step */
  m |= 1ull << 52;
  e -= 1023;
  if (e >= 16) return (uint16_t)(s | 0x7C00u);
  if (e >= -14) {
    uint64_t r = shr_rne(m, 42); /* 1024 .. 2048 */
    uint64_t h = ((uint64_t)(e + 15) << 10) + (r - 1024);
    return (uint16_t)(s | (h >= 0x7C00u ? 0x7C00u : h));
  }
  return (uint16_t)(s | shr_rne(m, 28 - e)); /* a half subnormal: units of 2^-24 (rounds up into the normals) */
}

static void put_be16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}

/* n placed instance records: each the 68-byte record `rec` with its model (u16 at +0), its position (pos: 3 doubles,
 * big-endian f32 at +38) and its 3 x 3 (R: 9 doubles row-major, big-endian halves at +50), FM4's instance frame (z = +AI
 * y; the game draws a vertex v of the model at flip_z(R v + pos)). out: n x 68 bytes. When box is not NULL, each
 * placement's world box in the render frame (z = -AI y; box: n x 6, min then max) of its model's box lo / hi (n x 3
 * each): the centre c = (lo + hi) / 2 and half size h = (hi - lo) / 2 through R (left-to-right sums, as place_boxes), the
 * half size by |R|. */
FM4TRACK_API int fm4track_place_insts(const uint8_t* rec, int64_t n, const uint16_t* model, const double* R,
                                      const double* pos, const double* lo, const double* hi, uint8_t* out, double* box) {
  int64_t k;
  int i;
  if (n < 0) return -1;
  for (k = 0; k < n; ++k) {
    uint8_t* o = out + 68 * k;
    const double* r = R + 9 * k;
    memcpy(o, rec, 68);
    put_be16(o, model[k]);
    for (i = 0; i < 3; ++i) {
      float f = (float)pos[3 * k + i];
      uint32_t u;
      memcpy(&u, &f, sizeof u);
      o[38 + 4 * i] = (uint8_t)(u >> 24);
      o[39 + 4 * i] = (uint8_t)(u >> 16);
      o[40 + 4 * i] = (uint8_t)(u >> 8);
      o[41 + 4 * i] = (uint8_t)u;
    }
    for (i = 0; i < 9; ++i) put_be16(o + 50 + 2 * i, f64_half(r[i]));
    if (box) {
      const double* a = lo + 3 * k;
      const double* b = hi + 3 * k;
      double c[3], h[3], w[3], wh[3];
      for (i = 0; i < 3; ++i) {
        c[i] = (a[i] + b[i]) / 2;
        h[i] = (b[i] - a[i]) / 2;
      }
      for (i = 0; i < 3; ++i) {
        w[i] = r[3 * i] * c[0] + r[3 * i + 1] * c[1] + r[3 * i + 2] * c[2] + pos[3 * k + i];
        wh[i] = fabs(r[3 * i]) * h[0] + fabs(r[3 * i + 1]) * h[1] + fabs(r[3 * i + 2]) * h[2];
      }
      w[2] = -w[2];
      for (i = 0; i < 3; ++i) {
        box[6 * k + i] = w[i] - wh[i];
        box[6 * k + 3 + i] = w[i] + wh[i];
      }
    }
  }
  return 0;
}

/* -- the DXT1 encoder (homespace_floor.encode_color_blocks, fm1env.encode_dxt1a) ------------------------------ */
/* The reductions as numpy 2.5 does them on an x86-64 PC with AVX2 (numpy's X86_V3 code,
 * the reference builds), found by testing: rgb.mean(1) and einsum("nki,nkj->nij") over the 16 texels
 * left to right; a sum of three along the contiguous axis (.sum(-1), np.linalg.norm) left to right; but einsum
 * "nij,nj->ni" and "nki,ni->nk" (contiguous three-element products, numpy's SIMD loop) as (p0 + p2) + p1. */

static int enc_565(const double* c, int* code) {
  int v[3], k;
  for (k = 0; k < 3; ++k) {
    double r = rint(c[k]);
    if (r != r) return -1; /* NaN: numpy's int cast is undefined; the Python decides */
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    v[k] = (int)r;
  }
  *code = ((v[0] >> 3) << 11) | ((v[1] >> 2) << 5) | (v[2] >> 3);
  return 0;
}

static void dec_565(int v, double* c) {
  const int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
  c[0] = (double)((r << 3) | (r >> 2));
  c[1] = (double)((g << 2) | (g >> 4));
  c[2] = (double)((b << 3) | (b >> 2));
}

/* One block (16 texels; texel k's colour at px + k * stride, 3 doubles) as homespace_floor.encode_color_blocks
 * writes it (BC1 four-colour mode): 8 bytes. -1 on a NaN. */
static int color_block(const double* px, int stride, uint8_t* out) {
  double mean[3], cen[16][3], cov[3][3], ax[3], t[16], lo[3], hi[3], c[3], p0[3], p1[3], pal[4][3], tmin, tmax;
  int i, j, k, it, c0, c1, eq;
  uint32_t bits = 0;
  for (j = 0; j < 3; ++j) {
    double s = px[j];
    for (k = 1; k < 16; ++k) s = s + px[k * stride + j];
    mean[j] = s / 16.0;
  }
  for (k = 0; k < 16; ++k)
    for (j = 0; j < 3; ++j) cen[k][j] = px[k * stride + j] - mean[j];
  for (i = 0; i < 3; ++i) {
    for (j = 0; j < 3; ++j) {
      double s = cen[0][i] * cen[0][j];
      for (k = 1; k < 16; ++k) s = s + cen[k][i] * cen[k][j];
      cov[i][j] = s;
    }
  }
  ax[0] = ax[1] = ax[2] = 1.0 / sqrt(3.0);
  for (it = 0; it < 8; ++it) { /* power iteration: the principal axis */
    double x[3], nrm;
    for (i = 0; i < 3; ++i) x[i] = (cov[i][0] * ax[0] + cov[i][2] * ax[2]) + cov[i][1] * ax[1];
    nrm = sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
    if (nrm != nrm) return -1;
    if (nrm < 1e-9) nrm = 1e-9;
    for (i = 0; i < 3; ++i) ax[i] = x[i] / nrm;
  }
  for (k = 0; k < 16; ++k) t[k] = (cen[k][0] * ax[0] + cen[k][2] * ax[2]) + cen[k][1] * ax[1];
  tmin = tmax = t[0];
  for (k = 1; k < 16; ++k) {
    if (t[k] != t[k]) return -1;
    if (t[k] < tmin) tmin = t[k];
    if (t[k] > tmax) tmax = t[k];
  }
  for (j = 0; j < 3; ++j) {
    double inset;
    lo[j] = mean[j] + ax[j] * tmin;
    hi[j] = mean[j] + ax[j] * tmax;
    inset = (hi[j] - lo[j]) / 32.0; /* a small inset, as common encoders do */
    c[j] = hi[j] - inset;
    p0[j] = lo[j] + inset; /* (scratch) */
  }
  if (enc_565(c, &c0) || enc_565(p0, &c1)) return -1;
  if (c0 < c1) {
    const int s = c0;
    c0 = c1;
    c1 = s;
  }
  eq = c0 == c1; /* flat block: four-colour mode needs c0 > c1 */
  if (eq && c0 > 0) c1 = c0 - 1;
  if (eq && c0 == 0) c0 = 1;
  dec_565(c0, p0);
  dec_565(c1, p1);
  for (j = 0; j < 3; ++j) {
    pal[0][j] = p0[j];
    pal[1][j] = p1[j];
    pal[2][j] = (2 * p0[j] + p1[j]) / 3;
    pal[3][j] = (p0[j] + 2 * p1[j]) / 3;
  }
  for (k = 0; k < 16; ++k) {
    double best = 0;
    int bi = 0;
    for (i = 0; i < 4; ++i) {
      const double d0 = px[k * stride] - pal[i][0], d1 = px[k * stride + 1] - pal[i][1], d2 = px[k * stride + 2] - pal[i][2];
      const double d = d0 * d0 + d1 * d1 + d2 * d2;
      if (d != d) return -1;
      if (i == 0 || d < best) {
        best = d;
        bi = i;
      }
    }
    bits |= (uint32_t)bi << (2 * k);
  }
  out[0] = (uint8_t)(c0 & 0xFF);
  out[1] = (uint8_t)(c0 >> 8);
  out[2] = (uint8_t)(c1 & 0xFF);
  out[3] = (uint8_t)(c1 >> 8);
  for (k = 0; k < 4; ++k) out[4 + k] = (uint8_t)(bits >> (8 * k));
  return 0;
}

/* homespace_floor.encode_color_blocks: n blocks of 16 texels of `ch` doubles each (the first three are RGB) into
 * out (n x 8 bytes). -1 (out unfinished) on a NaN. */
FM4TRACK_API int fm4track_encode_color_blocks(const double* blocks, int64_t n, int ch, uint8_t* out) {
  int64_t b;
  if (ch < 3) return -1;
  for (b = 0; b < n; ++b)
    if (color_block(blocks + b * 16 * ch, ch, out + 8 * b)) return -1;
  return 0;
}

/* fm1env.encode_dxt1a's pass over the blocks with a transparent texel (alpha < 128), after encode_color_blocks
 * wrote `out`: such a block in DXT1's three-colour mode (c0 <= c1, index 3 transparent), its colours the opaque
 * texels' box as 565 (truncated: int(c) * 31 // 255), indices by the summed absolute difference. blocks: n x 16 x 4
 * doubles (RGBA). */
FM4TRACK_API int fm4track_encode_dxt1a_holes(const double* blocks, int64_t n, uint8_t* out) {
  int64_t b;
  for (b = 0; b < n; ++b) {
    const double* px = blocks + b * 64;
    uint8_t* o = out + 8 * b;
    double lo[3], hi[3], e0[3], e1[3], pal[3][3];
    int holes[16], any = 0, op = 0, k, j, c0, c1;
    uint32_t bits = 0;
    for (k = 0; k < 16; ++k) {
      holes[k] = px[k * 4 + 3] < 128;
      any |= holes[k];
      op += !holes[k];
    }
    if (!any) continue;
    if (!op) { /* c0 = c1 = 0: every texel index 3, transparent */
      memset(o, 0, 4);
      memset(o + 4, 0xFF, 4);
      continue;
    }
    for (j = 0; j < 3; ++j) {
      lo[j] = INFINITY;
      hi[j] = -INFINITY;
    }
    for (k = 0; k < 16; ++k) {
      if (holes[k]) continue;
      for (j = 0; j < 3; ++j) {
        const double v = px[k * 4 + j];
        if (v != v || v < 0 || v >= 2147483647.0) return -1; /* int(c) as the Python takes it: 0 .. 255 here */
        if (v < lo[j]) lo[j] = v;
        if (v > hi[j]) hi[j] = v;
      }
    }
    c0 = ((int)lo[0] * 31 / 255) << 11 | ((int)lo[1] * 63 / 255) << 5 | ((int)lo[2] * 31 / 255);
    c1 = ((int)hi[0] * 31 / 255) << 11 | ((int)hi[1] * 63 / 255) << 5 | ((int)hi[2] * 31 / 255);
    if (c0 > c1) {
      const int s = c0;
      c0 = c1;
      c1 = s;
    }
    e0[0] = (double)((c0 >> 11) * 255) / 31;
    e0[1] = (double)((c0 >> 5 & 63) * 255) / 63;
    e0[2] = (double)((c0 & 31) * 255) / 31;
    e1[0] = (double)((c1 >> 11) * 255) / 31;
    e1[1] = (double)((c1 >> 5 & 63) * 255) / 63;
    e1[2] = (double)((c1 & 31) * 255) / 31;
    for (j = 0; j < 3; ++j) {
      pal[0][j] = e0[j];
      pal[1][j] = e1[j];
      pal[2][j] = (e0[j] + e1[j]) / 2;
    }
    for (k = 0; k < 16; ++k) {
      int bi = 0, i;
      if (holes[k]) {
        bi = 3;
      } else {
        double best = 0;
        for (i = 0; i < 3; ++i) {
          const double d = fabs(px[k * 4] - pal[i][0]) + fabs(px[k * 4 + 1] - pal[i][1]) + fabs(px[k * 4 + 2] - pal[i][2]);
          if (d != d) return -1;
          if (i == 0 || d < best) {
            best = d;
            bi = i;
          }
        }
      }
      bits |= (uint32_t)bi << (2 * k);
    }
    o[0] = (uint8_t)(c0 & 0xFF);
    o[1] = (uint8_t)(c0 >> 8);
    o[2] = (uint8_t)(c1 & 0xFF);
    o[3] = (uint8_t)(c1 >> 8);
    for (k = 0; k < 4; ++k) o[4 + k] = (uint8_t)(bits >> (8 * k));
  }
  return 0;
}

/* -- FM1's DXT levels (fm1track.decode_dxt) ------------------------------------------------------------ */

static void fm1_c565(unsigned v, int* c) {
  c[0] = (int)((v >> 11 & 31) * 255 / 31);
  c[1] = (int)((v >> 5 & 63) * 255 / 63);
  c[2] = (int)((v & 31) * 255 / 31);
}

static unsigned rd16(const uint8_t* p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const uint8_t* p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int max1(int v) { return v > 1 ? v : 1; }

/* One level of w x h (DXT5 when `dxt5`) into `out` (w * h * 4 RGBA bytes, the block padding cropped);
 * -1 if `len` is short of the level's blocks (the Python raises then). */
FM4TRACK_API int fm4track_fm1_decode_dxt(const uint8_t* data, size_t len, int w, int h, int dxt5, uint8_t* out) {
  const int bw = max1((w + 3) / 4), bh = max1((h + 3) / 4), bs = dxt5 ? 16 : 8;
  int by, bx, i;
  if (w < 1 || h < 1 || (size_t)bw * (size_t)bh * (size_t)bs > len) return -1;
  for (by = 0; by < bh; ++by) {
    for (bx = 0; bx < bw; ++bx) {
      const uint8_t* p = data + ((size_t)by * bw + bx) * bs;
      const uint8_t* cb = p + bs - 8;
      const unsigned c0 = rd16(cb), c1 = rd16(cb + 2);
      const uint32_t bits = rd32(cb + 4);
      int pal[4][3], a[3], b[3], k, opaque3, al[16];
      fm1_c565(c0, a);
      fm1_c565(c1, b);
      for (k = 0; k < 3; ++k) {
        pal[0][k] = a[k];
        pal[1][k] = b[k];
      }
      if (c0 > c1 || dxt5) {
        for (k = 0; k < 3; ++k) {
          pal[2][k] = (2 * a[k] + b[k]) / 3;
          pal[3][k] = (a[k] + 2 * b[k]) / 3;
        }
        opaque3 = 1;
      } else {
        for (k = 0; k < 3; ++k) {
          pal[2][k] = (a[k] + b[k]) / 2;
          pal[3][k] = 0;
        }
        opaque3 = 0;
      }
      if (dxt5) {
        const int a0 = p[0], a1 = p[1];
        uint64_t ib = 0;
        int tab[8];
        for (k = 0; k < 6; ++k) ib |= (uint64_t)p[2 + k] << (8 * k);
        tab[0] = a0;
        tab[1] = a1;
        if (a0 > a1) {
          for (k = 0; k < 6; ++k) tab[2 + k] = ((6 - k) * a0 + (1 + k) * a1) / 7;
        } else {
          for (k = 0; k < 4; ++k) tab[2 + k] = ((4 - k) * a0 + (1 + k) * a1) / 5;
          tab[6] = 0;
          tab[7] = 255;
        }
        for (k = 0; k < 16; ++k) al[k] = tab[(ib >> (3 * k)) & 7];
      }
      for (i = 0; i < 16; ++i) {
        const int ci = (int)((bits >> (2 * i)) & 3);
        const int y = by * 4 + i / 4, x = bx * 4 + i % 4;
        uint8_t* o;
        if (y >= h || x >= w) continue; /* the crop of the block padding */
        o = out + ((size_t)y * w + x) * 4;
        o[0] = (uint8_t)pal[ci][0];
        o[1] = (uint8_t)pal[ci][1];
        o[2] = (uint8_t)pal[ci][2];
        o[3] = (uint8_t)(dxt5 ? al[i] : (!opaque3 && ci == 3) ? 0 : 255);
      }
    }
  }
  return 0;
}

/* fm1track._mip_mismatch's sum and count (the Python returns tot / max(1, n)): level 1, decoded from `data`
 * past level 0, against a 2 x 2 box of `rgba0` (level 0 as decoded, w * h * 4). -1 as the decoder. */
FM4TRACK_API int fm4track_fm1_mismatch(const uint8_t* data, size_t len, int w, int h, int dxt5, const uint8_t* rgba0,
                                       int64_t* tot_out, int64_t* n_out) {
  const int bpb = dxt5 ? 16 : 8;
  const size_t l0 = (size_t)max1((w + 3) / 4) * (size_t)max1((h + 3) / 4) * (size_t)bpb;
  const int w1 = max1(w / 2), h1 = max1(h / 2);
  const int sy = max1(h1 / 48), sx = max1(w1 / 48);
  uint8_t* rgba1;
  int64_t tot = 0, n = 0;
  int x, y, c, dy, dx;
  if (l0 > len) return -1;
  rgba1 = (uint8_t*)malloc((size_t)w1 * (size_t)h1 * 4);
  if (!rgba1) return -2;
  if (fm4track_fm1_decode_dxt(data + l0, len - l0, w1, h1, dxt5, rgba1) != 0) {
    free(rgba1);
    return -1;
  }
  for (y = 0; y < h1; y += sy) {
    for (x = 0; x < w1; x += sx) {
      for (c = 0; c < 3; ++c) {
        int s = 0, d;
        for (dy = 0; dy < 2; ++dy) {
          for (dx = 0; dx < 2; ++dx) {
            const int yy = 2 * y + dy < h - 1 ? 2 * y + dy : h - 1;
            const int xx = 2 * x + dx < w - 1 ? 2 * x + dx : w - 1;
            s += rgba0[((size_t)yy * w + xx) * 4 + c];
          }
        }
        d = s / 4 - rgba1[((size_t)y * w1 + x) * 4 + c];
        tot += d < 0 ? -d : d;
        n += 1;
      }
    }
  }
  free(rgba1);
  *tot_out = tot;
  *n_out = n;
  return 0;
}

/* -- Xenos blocks (xds.decode_blocks) -------------------------------------------------------------------- */

/* kinds, as track_native.py numbers xds's names */
enum { K_DXT1 = 0, K_DXT3 = 1, K_DXT5 = 2, K_DXN = 3, K_DXT5A = 4, K_DXT3A = 5 };

static void xds_c565(unsigned c, int* o) {
  const int r = (int)(c >> 11 & 31), g = (int)(c >> 5 & 63), b = (int)(c & 31);
  o[0] = (r << 3) | (r >> 2);
  o[1] = (g << 2) | (g >> 4);
  o[2] = (b << 3) | (b >> 2);
}

/* xds._color_block: 16 RGBA texels */
static void xds_color_block(const uint8_t* blk, int four, int tex[16][4]) {
  const unsigned c0 = rd16(blk), c1 = rd16(blk + 2);
  const uint32_t bits = rd32(blk + 4);
  int a[3], b[3], pal[4][4], k, t;
  xds_c565(c0, a);
  xds_c565(c1, b);
  for (k = 0; k < 3; ++k) {
    pal[0][k] = a[k];
    pal[1][k] = b[k];
  }
  pal[0][3] = pal[1][3] = pal[2][3] = 255;
  if (four || c0 > c1) {
    for (k = 0; k < 3; ++k) {
      pal[2][k] = (2 * a[k] + b[k]) / 3;
      pal[3][k] = (a[k] + 2 * b[k]) / 3;
    }
    pal[3][3] = 255;
  } else {
    for (k = 0; k < 3; ++k) {
      pal[2][k] = (a[k] + b[k]) / 2;
      pal[3][k] = 0;
    }
    pal[3][3] = 0;
  }
  for (t = 0; t < 16; ++t) memcpy(tex[t], pal[(bits >> (2 * t)) & 3], sizeof(tex[t]));
}

/* xds._alpha_block: 16 values */
static void xds_alpha_block(const uint8_t* blk, int* out) {
  const int a0 = blk[0], a1 = blk[1];
  uint64_t bits = 0;
  int pal[8], i, t;
  for (i = 0; i < 6; ++i) bits |= (uint64_t)blk[2 + i] << (8 * i);
  pal[0] = a0;
  pal[1] = a1;
  if (a0 > a1) {
    for (i = 1; i < 7; ++i) pal[1 + i] = ((7 - i) * a0 + i * a1) / 7;
  } else {
    for (i = 1; i < 5; ++i) pal[1 + i] = ((5 - i) * a0 + i * a1) / 5;
    pal[6] = 0;
    pal[7] = 255;
  }
  for (t = 0; t < 16; ++t) out[t] = pal[(bits >> (3 * t)) & 7];
}

/* wb x hb blocks of `lin` into `out` ((wb * 4) * (hb * 4) * 4 bytes); -1 if `len` is short of them. */
FM4TRACK_API int fm4track_xds_decode_blocks(const uint8_t* lin, size_t len, int kind, int wb, int hb, uint8_t* out) {
  const int bpb = (kind == K_DXT1 || kind == K_DXT3A || kind == K_DXT5A) ? 8 : 16;
  const size_t w = (size_t)wb * 4;
  int by, bx, t;
  if (wb < 0 || hb < 0 || kind < K_DXT1 || kind > K_DXT3A || (size_t)wb * (size_t)hb * (size_t)bpb > len) return -1;
  for (by = 0; by < hb; ++by) {
    for (bx = 0; bx < wb; ++bx) {
      const uint8_t* blk = lin + ((size_t)by * wb + bx) * bpb;
      int tex[16][4], al[16], ys[16];
      switch (kind) {
        case K_DXT1:
          xds_color_block(blk, 0, tex);
          break;
        case K_DXT3:
          xds_color_block(blk + 8, 1, tex);
          for (t = 0; t < 16; ++t) tex[t][3] = ((blk[t >> 1] >> (4 * (t & 1))) & 15) * 17;
          break;
        case K_DXT5:
          xds_alpha_block(blk, al);
          xds_color_block(blk + 8, 1, tex);
          for (t = 0; t < 16; ++t) tex[t][3] = al[t];
          break;
        case K_DXN:
          xds_alpha_block(blk, al);
          xds_alpha_block(blk + 8, ys);
          for (t = 0; t < 16; ++t) {
            tex[t][0] = al[t];
            tex[t][1] = tex[t][2] = tex[t][3] = ys[t];
          }
          break;
        case K_DXT5A:
          xds_alpha_block(blk, al);
          for (t = 0; t < 16; ++t) tex[t][0] = tex[t][1] = tex[t][2] = tex[t][3] = al[t];
          break;
        default: /* K_DXT3A: 4-bit values */
          for (t = 0; t < 16; ++t) tex[t][0] = tex[t][1] = tex[t][2] = tex[t][3] = ((blk[t >> 1] >> (4 * (t & 1))) & 15) * 17;
          break;
      }
      for (t = 0; t < 16; ++t) {
        uint8_t* o = out + (((size_t)by * 4 + (t >> 2)) * w + (size_t)bx * 4 + (t & 3)) * 4;
        o[0] = (uint8_t)tex[t][0];
        o[1] = (uint8_t)tex[t][1];
        o[2] = (uint8_t)tex[t][2];
        o[3] = (uint8_t)tex[t][3];
      }
    }
  }
  return 0;
}

/* -- Xenos 2D tiling (xds.tiled_offset_2d, tile_into, untile; homespace_floor's block loops) ---------------- */

static int64_t align32(int64_t v) { return (v + 31) & ~(int64_t)31; }

/* xds.tiled_offset_2d: the byte offset of block (x, y) in a tiled 2D level (`pitch` in blocks). */
FM4TRACK_API int64_t fm4track_tiled_offset_2d(int64_t x, int64_t y, int64_t pitch, int log2_bpb) {
  int64_t macro, micro, offset;
  pitch = align32(pitch);
  macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (log2_bpb + 7);
  micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bpb;
  offset = macro + ((micro & ~(int64_t)0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~(int64_t)0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

static int log2_floor(int v) {
  int r = -1;
  while (v > 0) {
    v >>= 1;
    ++r;
  }
  return r; /* int.bit_length() - 1 */
}

/* xds._runs: blocks per contiguous run */
static int run_blocks(int bpb) {
  int r = 16 / bpb;
  if (r > 8) r = 8;
  return r < 1 ? 1 : r;
}

/* xds.tile_into: `lin` (wb x hb blocks of bpb bytes, row after row) into the tiled `raw`, in place. */
FM4TRACK_API int fm4track_tile_into(uint8_t* raw, size_t rawlen, const uint8_t* lin, size_t linlen, int wb, int hb,
                                    int64_t pitch, int bpb) {
  const int log2 = log2_floor(bpb), run = run_blocks(bpb);
  const size_t row = (size_t)wb * bpb;
  int pass, x, y;
  if (wb < 0 || hb < 0 || bpb < 1) return -1;
  for (pass = 0; pass < 2; ++pass) { /* pass 0: every copy in range; pass 1: the copies */
    for (y = 0; y < hb; ++y) {
      const size_t o = (size_t)y * row;
      for (x = 0; x < wb; x += run) {
        const int64_t s = fm4track_tiled_offset_2d(x, y, pitch, log2);
        const size_t n = (size_t)((run < wb - x ? run : wb - x)) * bpb;
        const size_t from = o + (size_t)x * bpb;
        if (pass == 0) {
          if (s < 0 || (uint64_t)s + n > rawlen || from + n > linlen) return -1;
        } else {
          memcpy(raw + s, lin + from, n);
        }
      }
    }
  }
  return 0;
}

/* xds.untile: the tiled `raw` as linear blocks into `out` (wb * hb * bpb bytes). */
FM4TRACK_API int fm4track_untile(const uint8_t* raw, size_t rawlen, int wb, int hb, int64_t pitch, int bpb, uint8_t* out) {
  const int log2 = log2_floor(bpb), run = run_blocks(bpb);
  const size_t row = (size_t)wb * bpb;
  int pass, x, y;
  if (wb < 0 || hb < 0 || bpb < 1) return -1;
  for (pass = 0; pass < 2; ++pass) {
    for (y = 0; y < hb; ++y) {
      const size_t o = (size_t)y * row;
      for (x = 0; x < wb; x += run) {
        const int64_t s = fm4track_tiled_offset_2d(x, y, pitch, log2);
        const size_t n = (size_t)((run < wb - x ? run : wb - x)) * bpb;
        if (pass == 0) {
          if (s < 0 || (uint64_t)s + n > rawlen) return -1;
        } else {
          memcpy(out + o + (size_t)x * bpb, raw + s, n);
        }
      }
    }
  }
  return 0;
}

/* homespace_floor.write_bix's loop: block (x, y) of `lin` (wb x hb blocks, row after row) to
 * dst[off + tiled_offset_2d(x0 + x, y0 + y, pitch)], in place. */
FM4TRACK_API int fm4track_tile_blocks(uint8_t* dst, size_t dstlen, int64_t off, const uint8_t* lin, size_t linlen,
                                      int wb, int hb, int64_t pitch, int bpb, int x0, int y0) {
  const int log2 = log2_floor(bpb);
  int pass, x, y;
  if (wb < 0 || hb < 0 || bpb < 1) return -1;
  if ((size_t)wb * (size_t)hb * (size_t)bpb > linlen) return -1;
  for (pass = 0; pass < 2; ++pass) {
    for (y = 0; y < hb; ++y) {
      for (x = 0; x < wb; ++x) {
        const int64_t q = off + fm4track_tiled_offset_2d(x0 + x, y0 + y, pitch, log2);
        if (pass == 0) {
          if (q < 0 || (uint64_t)q + (uint64_t)bpb > dstlen) return -1;
        } else {
          memcpy(dst + q, lin + ((size_t)y * wb + x) * bpb, (size_t)bpb);
        }
      }
    }
  }
  return 0;
}

/* homespace_floor._level_blocks: block (x, y) from raw[tiled_offset_2d(x0 + x, y0 + y, pitch)] into `out`
 * (wb * hb * bpb bytes, row after row). */
FM4TRACK_API int fm4track_untile_blocks(const uint8_t* raw, size_t rawlen, int wb, int hb, int64_t pitch, int bpb,
                                        int x0, int y0, uint8_t* out) {
  const int log2 = log2_floor(bpb);
  int pass, x, y;
  if (wb < 0 || hb < 0 || bpb < 1) return -1;
  for (pass = 0; pass < 2; ++pass) {
    for (y = 0; y < hb; ++y) {
      for (x = 0; x < wb; ++x) {
        const int64_t s = fm4track_tiled_offset_2d(x0 + x, y0 + y, pitch, log2);
        if (pass == 0) {
          if (s < 0 || (uint64_t)s + (uint64_t)bpb > rawlen) return -1;
        } else {
          memcpy(out + ((size_t)y * wb + x) * bpb, raw + s, (size_t)bpb);
        }
      }
    }
  }
  return 0;
}

/* -- the street's sun map and its cuts (fm1env.road_rays, road_parts' shade_at) ----------------------------------
 * An index of the occluders (fm1env.road_occluders: corner v0, edges e1 / e2, box lo / hi), made once per build and kept by
 * the Python: their triangles in the cells of a horizontal grid each box (a little grown) overlaps. fm4track_road_rays
 * gives road_rays' two answers per point from it: whether a ray towards the sun meets an occluder, whether one lies straight
 * above within cover_h. Each candidate triangle gets _ray_first's test, operation for operation, so a hit is a hit exactly when
 * the Python's is; the Python's own candidates (spheres round its 40 m groups) and these (the cells the ray crosses) both hold
 * every triangle a ray can meet, so the answers are the same. */
typedef struct {
  int64_t m, nx, nz;
  double x0, z0, cell, maxy;
  double *v0, *e1, *e2, *lo, *hi;
  int64_t *start, *items;
} fm4track_occ;

#define OCC_GROW 0.05

FM4TRACK_API void fm4track_occ_free(int64_t handle) {
  fm4track_occ* x = (fm4track_occ*)(intptr_t)handle;
  if (!x) return;
  free(x->v0); free(x->e1); free(x->e2); free(x->lo); free(x->hi); free(x->start); free(x->items);
  free(x);
}

FM4TRACK_API int64_t fm4track_occ_new(const double* v0, const double* e1, const double* e2, const double* lo, const double* hi,
                                      int64_t m, double cell) {
  fm4track_occ* x;
  int64_t k, total = 0, c;
  double x1 = -INFINITY, z1 = -INFINITY;
  size_t b3 = (size_t)(m > 0 ? m : 1) * 3 * sizeof(double);
  if (m < 0 || !(cell > 0)) return 0;
  x = (fm4track_occ*)calloc(1, sizeof(fm4track_occ));
  if (!x) return 0;
  x->m = m;
  x->cell = cell;
  x->v0 = (double*)malloc(b3); x->e1 = (double*)malloc(b3); x->e2 = (double*)malloc(b3);
  x->lo = (double*)malloc(b3); x->hi = (double*)malloc(b3);
  if (!x->v0 || !x->e1 || !x->e2 || !x->lo || !x->hi) { fm4track_occ_free((int64_t)(intptr_t)x); return 0; }
  if (m) {
    memcpy(x->v0, v0, (size_t)m * 3 * sizeof(double)); memcpy(x->e1, e1, (size_t)m * 3 * sizeof(double));
    memcpy(x->e2, e2, (size_t)m * 3 * sizeof(double)); memcpy(x->lo, lo, (size_t)m * 3 * sizeof(double));
    memcpy(x->hi, hi, (size_t)m * 3 * sizeof(double));
  }
  x->x0 = INFINITY; x->z0 = INFINITY; x->maxy = -INFINITY;
  for (k = 0; k < m; ++k) {
    if (lo[3 * k] < x->x0) x->x0 = lo[3 * k];
    if (lo[3 * k + 2] < x->z0) x->z0 = lo[3 * k + 2];
    if (hi[3 * k] > x1) x1 = hi[3 * k];
    if (hi[3 * k + 2] > z1) z1 = hi[3 * k + 2];
    if (hi[3 * k + 1] > x->maxy) x->maxy = hi[3 * k + 1];
  }
  if (m == 0) { x->x0 = x->z0 = 0; x1 = z1 = 0; x->maxy = 0; }
  x->x0 -= 1.0; x->z0 -= 1.0;
  x->nx = (int64_t)floor((x1 + 1.0 - x->x0) / cell) + 1;
  x->nz = (int64_t)floor((z1 + 1.0 - x->z0) / cell) + 1;
  if (x->nx < 1 || x->nz < 1 || x->nx * x->nz > ((int64_t)1 << 28)) { fm4track_occ_free((int64_t)(intptr_t)x); return 0; }
  x->start = (int64_t*)calloc((size_t)(x->nx * x->nz + 1), sizeof(int64_t));
  if (!x->start) { fm4track_occ_free((int64_t)(intptr_t)x); return 0; }
  /* two passes: count, then place (CSR) */
  for (c = 0; c < 2; ++c) {
    for (k = 0; k < m; ++k) {
      int64_t i0 = (int64_t)floor((lo[3 * k] - OCC_GROW - x->x0) / cell), i1 = (int64_t)floor((hi[3 * k] + OCC_GROW - x->x0) / cell);
      int64_t j0 = (int64_t)floor((lo[3 * k + 2] - OCC_GROW - x->z0) / cell), j1 = (int64_t)floor((hi[3 * k + 2] + OCC_GROW - x->z0) / cell);
      int64_t i, j;
      if (i0 < 0) i0 = 0; if (j0 < 0) j0 = 0; if (i1 >= x->nx) i1 = x->nx - 1; if (j1 >= x->nz) j1 = x->nz - 1;
      for (j = j0; j <= j1; ++j)
        for (i = i0; i <= i1; ++i) {
          if (c == 0) x->start[j * x->nx + i + 1]++;
          else x->items[x->start[j * x->nx + i]++] = k;
        }
    }
    if (c == 0) {
      for (k = 0; k < x->nx * x->nz; ++k) x->start[k + 1] += x->start[k];
      total = x->start[x->nx * x->nz];
      x->items = (int64_t*)malloc((size_t)(total > 0 ? total : 1) * sizeof(int64_t));
      if (!x->items) { fm4track_occ_free((int64_t)(intptr_t)x); return 0; }
    } else {
      /* the placing pass moved each start to its cell's end: back one cell */
      for (k = x->nx * x->nz; k > 0; --k) x->start[k] = x->start[k - 1];
      x->start[0] = 0;
    }
  }
  return (int64_t)(intptr_t)x;
}

/* _ray_first's test of one triangle k for one ray (origin org, direction dv): 1 and its distance when it hits beyond tmin */
static int occ_hit(const fm4track_occ* x, int64_t k, const double* org, const double* dv, double tmin, double* tout) {
  const double* p = x->v0 + 3 * k;
  const double* c = x->e1 + 3 * k;
  const double* b = x->e2 + 3 * k;
  double h0, h1, h2, a, f, s0, s1, s2, u, v, t, q0, q1, q2;
  h0 = dv[1] * b[2] - dv[2] * b[1];
  h1 = dv[2] * b[0] - dv[0] * b[2];
  h2 = dv[0] * b[1] - dv[1] * b[0];
  a = c[0] * h0 + c[1] * h1 + c[2] * h2;
  if (!(fabs(a) > 1e-9)) return 0;
  f = 1.0 / a;
  s0 = org[0] - p[0];
  s1 = org[1] - p[1];
  s2 = org[2] - p[2];
  u = f * (s0 * h0 + s1 * h1 + s2 * h2);
  q0 = s1 * c[2] - s2 * c[1];
  q1 = s2 * c[0] - s0 * c[2];
  q2 = s0 * c[1] - s1 * c[0];
  v = f * (q0 * dv[0] + q1 * dv[1] + q2 * dv[2]);
  t = f * (b[0] * q0 + b[1] * q1 + b[2] * q2);
  if (u >= 0 && v >= 0 && u + v <= 1 && t > tmin) {
    *tout = t;
    return 1;
  }
  return 0;
}

/* For each point o[r] (raised 0.4 m, as road_rays raises it): to_sun[r] = a ray towards `sun` (NULL: not asked) meets an
 * occluder beyond tmin; cover[r] = one lies straight above within (tmin, cover_h]. */
FM4TRACK_API int fm4track_road_rays(int64_t handle, const double* o, int64_t n, const double* sun, double cover_h, double tmin,
                                    uint8_t* to_sun, uint8_t* cover) {
  fm4track_occ* x = (fm4track_occ*)(intptr_t)handle;
  static const double up[3] = {0.0, 1.0, 0.0};
  int64_t r;
  uint32_t* stamp; /* the call's own (the index is shared: calls from several threads at once, bake)*/
  uint32_t mark = 0;
  if (!x || n < 0) return -1;
  stamp = (uint32_t*)calloc((size_t)(x->m > 0 ? x->m : 1), sizeof(uint32_t));
  if (!stamp) return -2;
  for (r = 0; r < n; ++r) {
    double c[3], t;
    int64_t i, j, s, hit = 0;
    c[0] = o[3 * r] + 0.0;
    c[1] = o[3 * r + 1] + 0.4;
    c[2] = o[3 * r + 2] + 0.0;
    /* straight up: the cell under the point */
    i = (int64_t)floor((c[0] - x->x0) / x->cell);
    j = (int64_t)floor((c[2] - x->z0) / x->cell);
    if (i >= 0 && j >= 0 && i < x->nx && j < x->nz) {
      for (s = x->start[j * x->nx + i]; s < x->start[j * x->nx + i + 1] && !hit; ++s) {
        int64_t k = x->items[s];
        if (x->hi[3 * k + 1] + OCC_GROW < c[1] || x->lo[3 * k] - OCC_GROW > c[0] || x->hi[3 * k] + OCC_GROW < c[0] ||
            x->lo[3 * k + 2] - OCC_GROW > c[2] || x->hi[3 * k + 2] + OCC_GROW < c[2])
          continue;
        if (occ_hit(x, k, c, up, tmin, &t) && t <= cover_h) hit = 1;
      }
    }
    cover[r] = (uint8_t)hit;
    if (sun) {
      /* towards the sun: the cells the ray's ground track crosses until it is above every occluder */
      double hl = sqrt(sun[0] * sun[0] + sun[2] * sun[2]), dmax, dx, dz, tx, tz, ddx, ddz;
      int64_t si, sj;
      hit = 0;
      if (++mark == 0) {
        memset(stamp, 0, (size_t)(x->m > 0 ? x->m : 1) * sizeof(uint32_t));
        mark = 1;
      }
      dmax = sun[1] > 1e-9 ? ((x->maxy + 1.0 - c[1]) / sun[1]) * hl + x->cell : 1e9;
      if (dmax < x->cell) dmax = x->cell;
      dx = hl > 1e-12 ? sun[0] / hl : 0.0;
      dz = hl > 1e-12 ? sun[2] / hl : 0.0;
      i = (int64_t)floor((c[0] - x->x0) / x->cell);
      j = (int64_t)floor((c[2] - x->z0) / x->cell);
      si = dx > 0 ? 1 : -1;
      sj = dz > 0 ? 1 : -1;
      ddx = fabs(dx) > 1e-12 ? x->cell / fabs(dx) : INFINITY;
      ddz = fabs(dz) > 1e-12 ? x->cell / fabs(dz) : INFINITY;
      tx = fabs(dx) > 1e-12 ? ((dx > 0 ? (double)(i + 1) * x->cell + x->x0 - c[0] : c[0] - ((double)i * x->cell + x->x0)) / fabs(dx)) : INFINITY;
      tz = fabs(dz) > 1e-12 ? ((dz > 0 ? (double)(j + 1) * x->cell + x->z0 - c[2] : c[2] - ((double)j * x->cell + x->z0)) / fabs(dz)) : INFINITY;
      for (;;) {
        if (i >= 0 && j >= 0 && i < x->nx && j < x->nz) {
          for (s = x->start[j * x->nx + i]; s < x->start[j * x->nx + i + 1]; ++s) {
            int64_t k = x->items[s];
            if (stamp[k] == mark) continue;
            stamp[k] = mark;
            if (occ_hit(x, k, c, sun, tmin, &t)) { hit = 1; break; }
          }
        } else if ((i < 0 && si < 0) || (i >= x->nx && si > 0) || (j < 0 && sj < 0) || (j >= x->nz && sj > 0)) {
          break; /* outside the grid and going further out: nothing more to meet */
        }
        if (hit) break;
        if (tx < tz) { if (tx > dmax) break; i += si; tx += ddx; }
        else { if (tz > dmax) break; j += sj; tz += ddz; }
      }
      to_sun[r] = (uint8_t)hit;
    }
  }
  free(stamp);
  return 0;
}

/* road_parts' shade_at: for each point q[r] the map's value from its k nearest points P (in 3D; the nearest first, equal
 * distances by number), w = 1 / (d + 0.5), sum(w S) / sum(w), the sums left to right from the nearest. */
FM4TRACK_API int fm4track_shade_at(const double* q, int64_t nq, const double* P, const double* S, int64_t np, int64_t k, double* out) {
  int64_t r, j, a;
  double bd[16];
  int64_t bi[16];
  if (k < 1 || k > 16 || np < k || nq < 0) return -1;
  for (r = 0; r < nq; ++r) {
    const double* p = q + 3 * r;
    int64_t have = 0;
    double num, den;
    for (j = 0; j < np; ++j) {
      const double d0 = p[0] - P[3 * j], d1 = p[1] - P[3 * j + 1], d2 = p[2] - P[3 * j + 2];
      const double d = d0 * d0 + d1 * d1 + d2 * d2;
      if (have == k && !(d < bd[k - 1])) continue;
      a = have < k ? have++ : k - 1;
      while (a > 0 && d < bd[a - 1]) {
        bd[a] = bd[a - 1];
        bi[a] = bi[a - 1];
        --a;
      }
      bd[a] = d;
      bi[a] = j;
    }
    num = 0.0;
    den = 0.0;
    for (a = 0; a < k; ++a) {
      const double w = 1.0 / (bd[a] + 0.5);
      num = num + w * S[bi[a]];
      den = den + w;
    }
    out[r] = num / den;
  }
  return 0;
}

/* -- the street's baked light (fm1env.road_bake_pieces) ---------------------------------------------------------------
 * fm4track_bake_heights: the street's height over each texel of a w x h grid (texel t, corner x0, z0; texel centres at
 * x0 + (i + 0.5) t): for each triangle (corners A, B, C) the texels of its box whose barycentric u, v (by x, z) lie within
 * 0.02 of it get max(y, A.y + u (B.y - A.y) + v (C.y - A.y)); y starts at -inf. Operation for operation the numpy of
 * fm1env._bake_heights_py. */
FM4TRACK_API int fm4track_bake_heights(const double* A, const double* B, const double* C, int64_t n, double x0, double z0, double t,
                                       int64_t w, int64_t h, double* y) {
  int64_t k, i, j;
  if (n < 0 || w < 1 || h < 1 || !(t > 0)) return -1;
  for (k = 0; k < n; ++k) {
    const double *a = A + 3 * k, *b = B + 3 * k, *c = C + 3 * k;
    double xmn = a[0], xmx = a[0], zmn = a[2], zmx = a[2], d;
    int64_t i0, i1, j0, j1;
    if (b[0] < xmn) xmn = b[0]; if (c[0] < xmn) xmn = c[0];
    if (b[0] > xmx) xmx = b[0]; if (c[0] > xmx) xmx = c[0];
    if (b[2] < zmn) zmn = b[2]; if (c[2] < zmn) zmn = c[2];
    if (b[2] > zmx) zmx = b[2]; if (c[2] > zmx) zmx = c[2];
    d = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2]);
    if (fabs(d) < 1e-12) continue;
    i0 = (int64_t)floor((xmn - x0) / t); i1 = (int64_t)floor((xmx - x0) / t) + 1;
    j0 = (int64_t)floor((zmn - z0) / t); j1 = (int64_t)floor((zmx - z0) / t) + 1;
    if (i0 < 0) i0 = 0; if (j0 < 0) j0 = 0; if (i1 > w - 1) i1 = w - 1; if (j1 > h - 1) j1 = h - 1;
    for (j = j0; j <= j1; ++j) {
      const double gz = z0 + ((double)j + 0.5) * t;
      for (i = i0; i <= i1; ++i) {
        const double gx = x0 + ((double)i + 0.5) * t;
        const double u = ((gx - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (gz - a[2])) / d;
        const double v = ((b[0] - a[0]) * (gz - a[2]) - (gx - a[0]) * (b[2] - a[2])) / d;
        if (u >= -0.02 && v >= -0.02 && u + v <= 1.02) {
          const double yy = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
          if (yy > y[j * w + i]) y[j * w + i] = yy;
        }
      }
    }
  }
  return 0;
}

/* fm4track_bake_ids: fm4track_bake_heights' rule, and the triangle each texel takes with its u, v there (cfg "road_bake"
 * "tunnel_ramp": the street's own lightmap under a roof): a texel takes a triangle whose height is above the one it has (of
 * equal heights the first stays); y starts at -inf, id at -1. Operation for operation fm1env._bake_ids_py. */
FM4TRACK_API int fm4track_bake_ids(const double* A, const double* B, const double* C, int64_t n, double x0, double z0, double t,
                                   int64_t w, int64_t h, double* y, int64_t* id, double* bu, double* bv) {
  int64_t k, i, j;
  if (n < 0 || w < 1 || h < 1 || !(t > 0)) return -1;
  for (k = 0; k < n; ++k) {
    const double *a = A + 3 * k, *b = B + 3 * k, *c = C + 3 * k;
    double xmn = a[0], xmx = a[0], zmn = a[2], zmx = a[2], d;
    int64_t i0, i1, j0, j1;
    if (b[0] < xmn) xmn = b[0]; if (c[0] < xmn) xmn = c[0];
    if (b[0] > xmx) xmx = b[0]; if (c[0] > xmx) xmx = c[0];
    if (b[2] < zmn) zmn = b[2]; if (c[2] < zmn) zmn = c[2];
    if (b[2] > zmx) zmx = b[2]; if (c[2] > zmx) zmx = c[2];
    d = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2]);
    if (fabs(d) < 1e-12) continue;
    i0 = (int64_t)floor((xmn - x0) / t); i1 = (int64_t)floor((xmx - x0) / t) + 1;
    j0 = (int64_t)floor((zmn - z0) / t); j1 = (int64_t)floor((zmx - z0) / t) + 1;
    if (i0 < 0) i0 = 0; if (j0 < 0) j0 = 0; if (i1 > w - 1) i1 = w - 1; if (j1 > h - 1) j1 = h - 1;
    for (j = j0; j <= j1; ++j) {
      const double gz = z0 + ((double)j + 0.5) * t;
      for (i = i0; i <= i1; ++i) {
        const double gx = x0 + ((double)i + 0.5) * t;
        const double u = ((gx - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (gz - a[2])) / d;
        const double v = ((b[0] - a[0]) * (gz - a[2]) - (gx - a[0]) * (b[2] - a[2])) / d;
        if (u >= -0.02 && v >= -0.02 && u + v <= 1.02) {
          const double yy = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
          if (yy > y[j * w + i]) {
            y[j * w + i] = yy;
            id[j * w + i] = k;
            bu[j * w + i] = u;
            bv[j * w + i] = v;
          }
        }
      }
    }
  }
  return 0;
}

/* fm4track_bake_reach: for each texel of a h x w grid with `want` set, the distance in texels to the nearest texel with `seed`
 * set whose height y is within dz of its own (a street on another level is not the way out), sqrt(dy^2 + dx^2) over the offsets
 * with dy^2 + dx^2 <= rad^2, else rad; 0 where `want` is not set (the depth under a roof, cfg "road_bake" "tunnel_ramp").
 * Integer squares, one square root: fm1env._bake_reach_py's values. */
FM4TRACK_API int fm4track_bake_reach(const uint8_t* seed, const uint8_t* want, const double* y, int64_t h, int64_t w, int64_t rad,
                                     double dz, double* out) {
  int64_t i, j, dy, dx;
  const int64_t r2 = rad * rad;
  if (h < 1 || w < 1 || rad < 0) return -1;
  for (j = 0; j < h; ++j)
    for (i = 0; i < w; ++i) {
      int64_t best = r2 + 1;
      if (!want[j * w + i]) { out[j * w + i] = 0.0; continue; }
      for (dy = -rad; dy <= rad; ++dy) {
        const int64_t jj = j + dy;
        if (jj < 0 || jj >= h || dy * dy >= best) continue;
        for (dx = -rad; dx <= rad; ++dx) {
          const int64_t ii = i + dx, d2 = dy * dy + dx * dx;
          if (ii < 0 || ii >= w || d2 >= best || d2 > r2) continue;
          if (seed[jj * w + ii] && fabs(y[jj * w + ii] - y[j * w + i]) <= dz) best = d2;
        }
      }
      out[j * w + i] = best <= r2 ? sqrt((double)best) : (double)rad;
    }
  return 0;
}

/* fm4track_bake_blur: a h x w grid blurred by the kernel k (n taps, the middle one at n / 2) down the columns, then along the
 * rows; outside the grid counts 0. Each sum left to right over the taps, as fm1env._bake_blur_py adds them. */
FM4TRACK_API int fm4track_bake_blur(const double* a, int64_t h, int64_t w, const double* k, int64_t n, double* out) {
  int64_t i, j, q, r = n / 2;
  double* tmp;
  if (h < 1 || w < 1 || n < 1) return -1;
  tmp = (double*)malloc((size_t)(h * w) * sizeof(double));
  if (!tmp) return -2;
  for (j = 0; j < h; ++j)
    for (i = 0; i < w; ++i) {
      double s = 0.0;
      for (q = 0; q < n; ++q) {
        const int64_t jj = j + q - r;
        if (jj >= 0 && jj < h) s = s + k[q] * a[jj * w + i];
      }
      tmp[j * w + i] = s;
    }
  for (j = 0; j < h; ++j)
    for (i = 0; i < w; ++i) {
      double s = 0.0;
      for (q = 0; q < n; ++q) {
        const int64_t ii = i + q - r;
        if (ii >= 0 && ii < w) s = s + k[q] * tmp[j * w + ii];
      }
      out[j * w + i] = s;
    }
  free(tmp);
  return 0;
}
