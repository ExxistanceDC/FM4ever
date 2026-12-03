/* fm4arcade: the slow inner loops of scripts\data\model3car.py (the arcade cars), as C for
 * FM4ever Setup's conversion. model3car.py calls them through ctypes when the native library
 * (fm4native, beside fzip.py) is there and keeps its Python loops as the fallback and the reference; each
 * function here does exactly what the Python it replaces does, in the same order of floating-point
 * operations, so both give the same bytes:
 *   - fm4arcade_nearest_hit: bake_decal's search for the surface beneath a decal texel (ray_triangle over
 *     the candidate faces, the hit nearest the decal's plane);
 *   - fm4arcade_near_boxes: near_faces (the faces whose bounding box comes within a distance of a point);
 *   - fm4arcade_mpcm_note: one note of multipcm_render (the Daytona USA voice) mixed into the output;
 *   - fm4arcade_raster_tri: one triangle of rasterise (the car-select picture);
 *   - fm4arcade_downscale: downscale (the half-size box filter of the atlas mips).
 *
 * Plain portable C99: no Python headers, no platform APIs. Python floats are IEEE doubles and Python
 * evaluates left to right without fused multiply-adds; FP_CONTRACT is off here (and the build passes
 * -ffp-contract=off where the compiler takes it), so every expression rounds as the Python one does. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4ARCADE_API __declspec(dllexport)
#else
#define FM4ARCADE_API __attribute__((visibility("default")))
#endif

/* The interface version: model3car.py checks it before use. */
#define FM4ARCADE_VERSION 1

FM4ARCADE_API int fm4arcade_version(void) { return FM4ARCADE_VERSION; }

/* model3car.ray_triangle (Moller-Trumbore): 1 and t, a, b of the hit (barycentric (1 - a - b, a, b)),
 * else 0. tri: p0, p1, p2 (9 doubles). */
static int ray_triangle(const double* tri, const double* o, const double* d, double* t, double* a_out,
                        double* b_out) {
  const double e1[3] = {tri[3] - tri[0], tri[4] - tri[1], tri[5] - tri[2]};
  const double e2[3] = {tri[6] - tri[0], tri[7] - tri[1], tri[8] - tri[2]};
  const double pv[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
  const double det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
  double inv, tv[3], qv[3], a, b;
  if (fabs(det) < 1e-12) return 0;
  inv = 1.0 / det;
  tv[0] = o[0] - tri[0];
  tv[1] = o[1] - tri[1];
  tv[2] = o[2] - tri[2];
  a = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
  if (a < -1e-4 || a > 1 + 1e-4) return 0;
  qv[0] = tv[1] * e1[2] - tv[2] * e1[1];
  qv[1] = tv[2] * e1[0] - tv[0] * e1[2];
  qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
  b = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * inv;
  if (b < -1e-4 || a + b > 1 + 1e-4) return 0;
  *t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
  *a_out = a;
  *b_out = b;
  return 1;
}

/* bake_decal's candidate loop: of the n triangles (9 doubles each, in the candidates' order), the hit of
 * the ray o + t d with 0 <= t <= 2 reach nearest to t = reach (the first of equals). Returns its index and
 * out[0..2] = t, a, b, or -1. */
FM4ARCADE_API int fm4arcade_nearest_hit(const double* tris, int n, double ox, double oy, double oz, double dx,
                                        double dy, double dz, double reach, double* out) {
  const double o[3] = {ox, oy, oz}, d[3] = {dx, dy, dz};
  const double far = 2 * reach;
  int best = -1, i;
  double bt = 0.0, ba = 0.0, bb = 0.0;
  for (i = 0; i < n; ++i) {
    double t, a, b;
    if (!ray_triangle(tris + 9 * (size_t)i, o, d, &t, &a, &b)) continue;
    if (0.0 <= t && t <= far && (best < 0 || fabs(t - reach) < fabs(bt - reach))) {
      best = i;
      bt = t;
      ba = a;
      bb = b;
    }
  }
  if (best >= 0) {
    out[0] = bt;
    out[1] = ba;
    out[2] = bb;
  }
  return best;
}

/* near_faces: boxes are n x (min x, y, z, max x, y, z); writes the indices of those within dist of c
 * (min - dist <= c <= max + dist on every axis) to idx in order, returns their count. */
FM4ARCADE_API int fm4arcade_near_boxes(const double* boxes, int n, double cx, double cy, double cz, double dist,
                                       int* idx) {
  const double c[3] = {cx, cy, cz};
  int count = 0, i, k;
  for (i = 0; i < n; ++i) {
    const double* bx = boxes + 6 * (size_t)i;
    int in = 1;
    for (k = 0; k < 3 && in; ++k) in = bx[k] - dist <= c[k] && c[k] <= bx[3 + k] + dist;
    if (in) idx[count++] = i;
  }
  return count;
}

/* multipcm_render's inner loop for one note: rom = the sample ROM; start, loop, end from its table entry;
 * inc the step per output sample; ns samples from output index i0 (negative: begun before the span);
 * i_off the key-off sample; rel the release time; held = off - on; mono and tlg its pan and level gains;
 * out the n_out mix (doubles, added to). Returns 0, or -1 where a sample read lies past the ROM's end
 * (the Python raises IndexError there; the samples before it are mixed, as there). */
FM4ARCADE_API int fm4arcade_mpcm_note(double* out, int64_t n_out, const uint8_t* rom, int64_t rom_size,
                                       int64_t start, int64_t loop, int64_t end, double inc, int64_t ns, int64_t i0,
                                       int64_t i_off, double rel, double held, int64_t rate, double mono,
                                       double tlg) {
  const int64_t loop_len = end - loop > 1 ? end - loop : 1;
  double pos = 0.0;
  int64_t i;
  for (i = 0; i < ns; ++i) {
    const int64_t j = i0 + i;
    if (j >= n_out) break;
    if (j >= 0) {
      const double p = pos >= (double)end ? (double)loop + fmod(pos - (double)end, (double)loop_len) : pos;
      const int64_t ip = (int64_t)p;
      const int64_t ip2 = ip + 1 >= end ? loop : ip + 1;
      int av, bv;
      double a, b, db, w;
      if (start + ip < 0 || start + ip >= rom_size || start + ip2 < 0 || start + ip2 >= rom_size) return -1;
      av = rom[start + ip];
      bv = rom[start + ip2];
      a = (double)(av > 127 ? av - 256 : av);
      b = (double)(bv > 127 ? bv - 256 : bv);
      if (i < i_off) {
        db = -0.0;
      } else if (rel > 0) {
        db = -0.0 - 96.0 / rel * ((double)i / (double)rate - held);
        if (-120.0 > db) db = -120.0;
      } else {
        db = -120.0;
      }
      w = (a + (b - a) * (p - (double)ip)) / 128.0 * (pow(10.0, db / 20.0) * tlg);
      out[j] += w * mono;
    }
    pos += inc;
  }
  return 0;
}

/* rasterise's pixel loop for one triangle: screen corners (ax, ay, az) .. (cx, cy, cz), det, the box
 * x0..x1, y0..y1 (inclusive), the shade; textured: uv = 3 (u, v) pairs and tex an RGBA image tsize
 * square, else col (3 bytes). img RGBA W x H, depth W x H doubles. */
FM4ARCADE_API void fm4arcade_raster_tri(uint8_t* img, double* depth, int W, int H, double ax, double ay, double az,
                                        double bx, double by, double bz, double cx, double cy, double cz, double det,
                                        int x0, int x1, int y0, int y1, double shade, int textured, const double* uv,
                                        const uint8_t* tex, int tsize, const uint8_t* col) {
  int px, py;
  (void)H;
  for (py = y0; py <= y1; ++py) {
    const double fy = py + 0.5;
    for (px = x0; px <= x1; ++px) {
      const double fx = px + 0.5;
      const double l0 = ((by - cy) * (fx - cx) + (cx - bx) * (fy - cy)) / det;
      const double l1 = ((cy - ay) * (fx - cx) + (ax - cx) * (fy - cy)) / det;
      const double l2 = 1.0 - l0 - l1;
      const size_t i = (size_t)py * (size_t)W + (size_t)px;
      double z, v;
      const uint8_t* c;
      int k;
      if (l0 < 0 || l1 < 0 || l2 < 0) continue;
      z = l0 * az + l1 * bz + l2 * cz;
      if (z <= depth[i]) continue;
      depth[i] = z;
      if (textured) {
        const double tu = l0 * uv[0] + l1 * uv[2] + l2 * uv[4];
        const double tv = l0 * uv[1] + l1 * uv[3] + l2 * uv[5];
        double fv = tv * tsize, fu = tu * tsize;
        int iv, iu;
        /* Python's int() truncates toward zero; the clamps below come after it, as there */
        iv = fv >= 2147483647.0 ? 2147483647 : fv <= -2147483648.0 ? -2147483647 - 1 : (int)fv;
        iu = fu >= 2147483647.0 ? 2147483647 : fu <= -2147483648.0 ? -2147483647 - 1 : (int)fu;
        if (iv < 0) iv = 0;
        if (iv > tsize - 1) iv = tsize - 1;
        if (iu < 0) iu = 0;
        if (iu > tsize - 1) iu = tsize - 1;
        c = tex + ((size_t)iv * (size_t)tsize + (size_t)iu) * 4;
      } else {
        c = col;
      }
      for (k = 0; k < 3; ++k) {
        v = c[k] * shade;
        img[i * 4 + k] = (uint8_t)(v >= 255.0 ? 255 : (int)v);
      }
      img[i * 4 + 3] = 255;
    }
  }
}

/* downscale: the half-size box filter of a square RGBA image (size x size -> size / 2). */
FM4ARCADE_API void fm4arcade_downscale(const uint8_t* img, int size, uint8_t* out) {
  const int s2 = size / 2;
  int x, y, c;
  for (y = 0; y < s2; ++y) {
    const uint8_t* r0 = img + (size_t)(2 * y) * (size_t)size * 4;
    const uint8_t* r1 = r0 + (size_t)size * 4;
    for (x = 0; x < s2; ++x) {
      const uint8_t* a = r0 + 8 * (size_t)x;
      const uint8_t* b = r1 + 8 * (size_t)x;
      uint8_t* o = out + ((size_t)y * (size_t)s2 + (size_t)x) * 4;
      for (c = 0; c < 4; ++c) o[c] = (uint8_t)((a[c] + a[4 + c] + b[c] + b[4 + c] + 2) >> 2);
    }
  }
}
