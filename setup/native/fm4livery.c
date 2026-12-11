/* fm4livery: the slow loops of scripts\data\liverymask.py (livery masks made from a car port's own body)
 * as C, for FM4ever Setup's car builds (hzcar.py) and the rebuilds while a port is made. liverymask.py binds them
 * through ctypes when the native library (fm4native, beside fzip.py) is there; the Python each replaces stays as the
 * fallback and the reference, and both give the same bytes:
 *   - fm4livery_raster: raster_py (triangle coverage by texel centres, edges included, bits OR-ed in);
 *   - fm4livery_masks: masks_py (each view's mask grown into free texels, the sheet trim kept clear, the boxes);
 *   - fm4livery_tga: tga_py (FM4's mask picture: 32-bit run-length TGA, bottom-up).
 *
 * Plain portable C99: no Python headers, no platform APIs. Python floats are IEEE doubles and numpy evaluates each
 * expression left to right without fused multiply-adds; FP_CONTRACT is off here (and the build passes
 * -ffp-contract=off), so every edge function rounds as the Python one does. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4LIVERY_API __declspec(dllexport)
#else
#define FM4LIVERY_API __attribute__((visibility("default")))
#endif

/* The interface version: liverymask.py checks it before use. */
#define FM4LIVERY_VERSION 1
#define FM4LIVERY_VIEWS 6
#define FM4LIVERY_TRIM_BIT 6

FM4LIVERY_API int fm4livery_version(void) { return FM4LIVERY_VERSION; }

static double py_min3(double a, double b, double c) {
  double m = a;
  if (b < m) m = b;
  if (c < m) m = c;
  return m;
}

static double py_max3(double a, double b, double c) {
  double m = a;
  if (b > m) m = b;
  if (c > m) m = c;
  return m;
}

/* raster_py: corners n x 6 doubles (x0 y0 x1 y1 x2 y2, texels), bits n bytes, out size x size bytes (OR-ed). */
FM4LIVERY_API int fm4livery_raster(const double* corners, const uint8_t* bits, int64_t n, int size, uint8_t* out) {
  if (size <= 0 || n < 0 || (n > 0 && (!corners || !bits)) || !out) return 1;
  for (int64_t k = 0; k < n; k++) {
    const double* c = corners + 6 * k;
    double x0 = c[0], y0 = c[1], x1 = c[2], y1 = c[3], x2 = c[4], y2 = c[5];
    const double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0.0 || area != area) continue;
    if (area < 0.0) {
      double t = x1;
      x1 = x2;
      x2 = t;
      t = y1;
      y1 = y2;
      y2 = t;
    }
    const double lo_x = py_min3(x0, x1, x2), hi_x = py_max3(x0, x1, x2);
    const double lo_y = py_min3(y0, y1, y2), hi_y = py_max3(y0, y1, y2);
    double fi0 = ceil(lo_x - 0.5), fi1 = floor(hi_x - 0.5);
    double fj0 = ceil(lo_y - 0.5), fj1 = floor(hi_y - 0.5);
    if (fi0 < 0) fi0 = 0;
    if (fj0 < 0) fj0 = 0;
    if (fi1 > size - 1) fi1 = size - 1;
    if (fj1 > size - 1) fj1 = size - 1;
    if (fi0 > fi1 || fj0 > fj1) continue;
    const int i0 = (int)fi0, i1 = (int)fi1, j0 = (int)fj0, j1 = (int)fj1;
    const uint8_t b = bits[k];
    for (int j = j0; j <= j1; j++) {
      const double py = (double)j + 0.5;
      uint8_t* row = out + (size_t)j * (size_t)size;
      for (int i = i0; i <= i1; i++) {
        const double px = (double)i + 0.5;
        const double e0 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
        const double e1 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
        const double e2 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
        if (e0 >= 0.0 && e1 >= 0.0 && e2 >= 0.0) row[i] |= b;
      }
    }
  }
  return 0;
}

/* _dilate: m grown by r texels (a square neighbourhood, inside the picture); m and out size x size, 0 / 1 */
static void dilate(const uint8_t* m, int size, int r, uint8_t* out) {
  const size_t nn = (size_t)size * (size_t)size;
  uint8_t* tmp = (uint8_t*)malloc(nn);
  if (!tmp) {
    memcpy(out, m, nn);
    return;
  }
  /* separable: the square neighbourhood's OR = rows' OR of columns' OR */
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      uint8_t v = 0;
      const int a = x - r < 0 ? 0 : x - r, b = x + r > size - 1 ? size - 1 : x + r;
      for (int k = a; k <= b && !v; k++) v = m[(size_t)y * size + k];
      tmp[(size_t)y * size + x] = v;
    }
  }
  for (int y = 0; y < size; y++) {
    const int a = y - r < 0 ? 0 : y - r, b = y + r > size - 1 ? size - 1 : y + r;
    for (int x = 0; x < size; x++) {
      uint8_t v = 0;
      for (int k = a; k <= b && !v; k++) v = tmp[(size_t)k * size + x];
      out[(size_t)y * size + x] = v;
    }
  }
  free(tmp);
}

/* masks_py: cov size x size (bit v = view v's triangles, bit 6 = trim); alpha 6 x size x size (0 / 255); rects 6 x 4
 * int32 (col0 row0 col1 row1 inclusive, -1 when empty). */
FM4LIVERY_API int fm4livery_masks(const uint8_t* cov, int size, int r, uint8_t* alpha, int32_t* rects) {
  if (!cov || !alpha || !rects || size <= 0 || r < 0) return 1;
  const size_t nn = (size_t)size * (size_t)size;
  uint8_t* raw = (uint8_t*)malloc(nn);
  uint8_t* cand = (uint8_t*)calloc(FM4LIVERY_VIEWS, nn);
  uint8_t* count = (uint8_t*)calloc(nn, 1);
  if (!raw || !cand || !count) {
    free(raw);
    free(cand);
    free(count);
    return 2;
  }
  for (int v = 0; v < FM4LIVERY_VIEWS; v++) {
    const uint8_t bit = (uint8_t)(1u << v);
    const uint8_t other = (uint8_t)(0x3Fu & ~bit);
    for (size_t i = 0; i < nn; i++) raw[i] = (cov[i] & bit) ? 1 : 0;
    uint8_t* c = cand + (size_t)v * nn;
    dilate(raw, size, r, c);
    for (size_t i = 0; i < nn; i++) {
      if ((cov[i] & other) || (cov[i] & (1u << FM4LIVERY_TRIM_BIT))) c[i] = 0;
      count[i] = (uint8_t)(count[i] + c[i]);
    }
  }
  for (int v = 0; v < FM4LIVERY_VIEWS; v++) {
    const uint8_t bit = (uint8_t)(1u << v);
    const uint8_t* c = cand + (size_t)v * nn;
    uint8_t* a = alpha + (size_t)v * nn;
    int32_t c0 = -1, r0 = -1, c1 = -1, r1 = -1;
    for (int y = 0; y < size; y++) {
      for (int x = 0; x < size; x++) {
        const size_t i = (size_t)y * size + x;
        const int trim = (cov[i] >> FM4LIVERY_TRIM_BIT) & 1;
        const int fin = (((cov[i] & bit) != 0) && !trim) || (c[i] && count[i] < 2);
        a[i] = fin ? 255 : 0;
        if (fin) {
          if (c0 < 0 || x < c0) c0 = x;
          if (x > c1) c1 = x;
          if (r0 < 0) r0 = y;
          r1 = y;
        }
      }
    }
    rects[4 * v + 0] = c0;
    rects[4 * v + 1] = r0;
    rects[4 * v + 2] = c1;
    rects[4 * v + 3] = r1;
  }
  free(raw);
  free(cand);
  free(count);
  return 0;
}

static uint8_t* put_px(uint8_t* o, uint32_t p) {
  o[0] = (uint8_t)(p >> 24);
  o[1] = (uint8_t)(p >> 16);
  o[2] = (uint8_t)(p >> 8);
  o[3] = (uint8_t)p;
  return o + 4;
}

/* tga_py: alpha size x size (non-zero = set), rect 4 int32; out cap bytes. Returns the length, or -1. */
FM4LIVERY_API int64_t fm4livery_tga(const uint8_t* alpha, const int32_t* rect, int size, uint8_t* out, int64_t cap) {
  if (!alpha || !rect || !out || size <= 0 || size > 65535) return -1;
  uint32_t* px = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)size);
  if (!px) return -1;
  int64_t n = 0;
  static const uint8_t head[12] = {0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  if (cap < 18) {
    free(px);
    return -1;
  }
  memcpy(out, head, 12);
  out[12] = (uint8_t)(size & 0xFF);
  out[13] = (uint8_t)(size >> 8);
  out[14] = (uint8_t)(size & 0xFF);
  out[15] = (uint8_t)(size >> 8);
  out[16] = 32;
  out[17] = 0;
  n = 18;
  const int32_t c0 = rect[0], r0 = rect[1], c1 = rect[2], r1 = rect[3];
  for (int fr = 0; fr < size; fr++) {
    const int row = size - 1 - fr;
    for (int x = 0; x < size; x++) px[x] = 0;
    if (r0 <= row && row <= r1) {
      const uint8_t* a = alpha + (size_t)row * size;
      for (int col = c0; col <= c1; col++)
        if (col >= 0 && col < size) px[col] = 0xFFFFFF00u | (a[col] ? 0xFFu : 0u);
    }
    int x = 0;
    while (x < size) {
      int k = 1;
      while (x + k < size && k < 127 && px[x + k] == px[x]) k++;
      if (k >= 2) {
        if (n + 5 > cap) goto full;
        out[n++] = (uint8_t)(0x80 | (k - 1));
        put_px(out + n, px[x]);
        n += 4;
        x += k;
        continue;
      }
      const int s = x;
      x += 1;
      while (x < size && x - s < 128 && !(x + 1 < size && px[x + 1] == px[x])) x++;
      if (n + 1 + 4 * (int64_t)(x - s) > cap) goto full;
      out[n++] = (uint8_t)(x - s - 1);
      for (int q = s; q < x; q++) {
        put_px(out + n, px[q]);
        n += 4;
      }
    }
  }
  free(px);
  return n;
full:
  free(px);
  return -1;
}
