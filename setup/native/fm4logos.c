/* fm4logos: the make logos FM4 draws on a white card (Mitsubishi, Porsche, Wiesmann) made like the other makes' from
 * the player's own textures, for the shared strings pack (scripts\data\makelogos.py, which binds these through ctypes
 * when the native library fm4native is beside fzip.py; its Python stays the reference and the fallback, and both give
 * the same bytes):
 *   - fm4logos_recipe: makelogos.recipe_py (colour to alpha against white inside the card, the card's edge cleared,
 *     the dark lettering turned white, FM4's drop shadow: hzmakes.Image.shadowed);
 *   - fm4logos_decode / fm4logos_encode: xds.Xds.decode_rgba / encode_rgba for one-level 8_8_8_8 textures (the
 *     top level read, any endian, tiled or linear, the fetch constant's swizzle);
 *   - fm4logos_make: the three in a row, a logo's source .xds and template .xds to the new .xds;
 *   - fm4logos_part: makelogos.part_py, an upgrade-shop maker logo FM4 lists but has no picture for, from the donor
 *     game's own (a logo on white): colour to alpha, the edge cleared, the logo moved to the middle of FM4's tile size.
 *
 * Plain portable C99: no Python headers, no platform APIs. The colour-to-alpha step is numpy's float64 arithmetic and
 * the shadow's blur Python's (its sum() of floats with Neumaier's compensation, as CPython 3.12 and later add them);
 * FP_CONTRACT is off here (and the build passes -ffp-contract=off), so every operation rounds as there. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4LOGOS_API __declspec(dllexport)
#else
#define FM4LOGOS_API __attribute__((visibility("default")))
#endif

/* The interface version: makelogos.py checks it before use (2: fm4logos_part). */
#define FM4LOGOS_VERSION 2
#define FM4LOGOS_WHITEN 1
#define FM4LOGOS_SHADOW 2

FM4LOGOS_API int fm4logos_version(void) { return FM4LOGOS_VERSION; }

/* -- the recipe ------------------------------------------------------------------------------------------------ */

typedef struct {
  int x0, y0, x1, y1; /* inclusive; x0 < 0: none */
} Box;

/* makelogos.card_box: the pixels whose alpha is above thr */
static Box card_box(const uint8_t* px, int w, int h, int thr) {
  Box b = {-1, -1, -1, -1};
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      if (px[((size_t)y * w + x) * 4 + 3] > thr) {
        if (b.x0 < 0 || x < b.x0) b.x0 = x;
        if (x > b.x1) b.x1 = x;
        if (b.y0 < 0) b.y0 = y;
        b.y1 = y;
      }
    }
  }
  return b;
}

static double clampd(double v, double lo, double hi) {
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  return v;
}

/* Python's round() / numpy's round on a value in [0, 255]: half to even (rint in the default rounding mode) */
static uint8_t round_half_even(double v) { return (uint8_t)rint(v); }

/* makelogos.cut_py */
static void cut(const uint8_t* src, int w, int h, Box box, uint8_t* out) {
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const size_t k = ((size_t)y * w + x) * 4;
      double a = src[k + 3] / 255.0;
      if (box.x0 >= 0 && !(box.y0 <= y && y <= box.y1 && box.x0 <= x && x <= box.x1)) a = 0.0;
      double c[3], rgb[3], a2 = 0.0;
      for (int i = 0; i < 3; i++) {
        c[i] = src[k + i] >= 247 ? 255.0 : (double)src[k + i];
        const double d = (255.0 - c[i]) / 255.0;
        if (i == 0 || d > a2) a2 = d;
      }
      if (a2 > 0) {
        const double base = 255.0 * (1.0 - a2);
        for (int i = 0; i < 3; i++) rgb[i] = (c[i] - base) / a2;
      } else {
        rgb[0] = rgb[1] = rgb[2] = 0.0;
      }
      for (int i = 0; i < 3; i++) out[k + i] = round_half_even(clampd(rgb[i], 0.0, 255.0));
      out[k + 3] = round_half_even(clampd(a * a2, 0.0, 1.0) * 255.0);
    }
  }
}

/* makelogos.clear_border */
static void clear_border(uint8_t* px, int w, Box b) {
  if (b.x0 < 0) return;
  for (int y = b.y0; y <= b.y1; y++) {
    const int edge_row = y < b.y0 + 2 || y >= b.y1 - 1;
    for (int x = b.x0; x <= b.x1; x++)
      if (edge_row || x < b.x0 + 2 || x >= b.x1 - 1) px[((size_t)y * w + x) * 4 + 3] = 0;
  }
}

static int max3i(int a, int b, int c) { return a > b ? (a > c ? a : c) : (b > c ? b : c); }
static int min3i(int a, int b, int c) { return a < b ? (a < c ? a : c) : (b < c ? b : c); }

/* makelogos.whiten_py */
static void whiten(uint8_t* px, int w, int h) {
  Box e = {-1, -1, -1, -1};
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const uint8_t* p = px + ((size_t)y * w + x) * 4;
      if (max3i(p[0], p[1], p[2]) - min3i(p[0], p[1], p[2]) > 60 && p[3] > 128) {
        if (e.x0 < 0 || x < e.x0) e.x0 = x;
        if (x > e.x1) e.x1 = x;
        if (e.y0 < 0) e.y0 = y;
        e.y1 = y;
      }
    }
  }
  if (e.x0 >= 0) {
    e.x0 = e.x0 - 2 < 0 ? 0 : e.x0 - 2;
    e.y0 = e.y0 - 2 < 0 ? 0 : e.y0 - 2;
    e.x1 = e.x1 + 2 > w - 1 ? w - 1 : e.x1 + 2;
    e.y1 = e.y1 + 2 > h - 1 ? h - 1 : e.y1 + 2;
  }
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      uint8_t* p = px + ((size_t)y * w + x) * 4;
      if (p[3] == 0 || max3i(p[0], p[1], p[2]) - min3i(p[0], p[1], p[2]) >= 48 ||
          (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000 >= 140)
        continue;
      if (e.x0 >= 0 && e.x0 <= x && x <= e.x1 && e.y0 <= y && y <= e.y1) continue;
      p[0] = p[1] = p[2] = 255;
    }
  }
}

/* CPython's sum() of floats (3.12 and later): the first item added to the integer 0, then Neumaier's compensated sum,
 * the compensation added at the end when it is not zero and finite */
static double py_sum(const double* v, int n) {
  if (n <= 0) return 0.0;
  double f = 0.0 + v[0], c = 0.0;
  for (int i = 1; i < n; i++) {
    const double x = v[i], t = f + x;
    if (fabs(f) >= fabs(x))
      c += (f - t) + x;
    else
      c += (x - t) + f;
    f = t;
  }
  if (c != 0.0 && isfinite(c)) f += c;
  return f;
}

/* hzmakes.Image.shadowed(radius 6, dx 4, dy 6, opacity 0.6): a box blur x3 of the alpha along rows, then x3 along
 * columns (the edges repeated), as a black shadow under the image, offset; the image composited over it with
 * hzmakes.Image.paste's integer arithmetic. The first pass sums integers (exact here too). */
static int shadowed(const uint8_t* src, int w, int h, uint8_t* out) {
  enum { R = 6, DX = 4, DY = 6 };
  const int n = 2 * R + 1;
  const size_t nn = (size_t)w * (size_t)h;
  double* vals = (double*)malloc(sizeof(double) * nn);
  double* tmp = (double*)malloc(sizeof(double) * nn);
  double* win = (double*)malloc(sizeof(double) * (size_t)n);
  if (!vals || !tmp || !win) {
    free(vals);
    free(tmp);
    free(win);
    return 2;
  }
  for (size_t i = 0; i < nn; i++) vals[i] = src[i * 4 + 3];
  int first = 1;
  for (int horizontal = 1; horizontal >= 0; horizontal--) {
    for (int pass = 0; pass < 3; pass++) {
      const int lines = horizontal ? h : w, size = horizontal ? w : h;
      for (int ln = 0; ln < lines; ln++) {
#define IDX(i) (horizontal ? (size_t)ln * w + (size_t)(i) : (size_t)(i) * w + (size_t)ln)
        double s;
        for (int j = -R; j <= R; j++) {
          int q = j < 0 ? 0 : j;
          if (q > size - 1) q = size - 1;
          win[j + R] = vals[IDX(q)];
        }
        if (first) {
          s = 0.0; /* integers: exact */
          for (int j = 0; j < n; j++) s += win[j];
        } else {
          s = py_sum(win, n);
        }
        for (int i = 0; i < size; i++) {
          tmp[IDX(i)] = s / (double)n;
          const int ia = i + R + 1 > size - 1 ? size - 1 : i + R + 1;
          const int ib = i - R < 0 ? 0 : i - R;
          s += vals[IDX(ia)] - vals[IDX(ib)];
        }
#undef IDX
      }
      double* t = vals;
      vals = tmp;
      tmp = t;
      first = 0;
    }
  }
  memset(out, 0, nn * 4);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const int sx = x - DX, sy = y - DY;
      if (sx >= 0 && sx < w && sy >= 0 && sy < h) out[((size_t)y * w + x) * 4 + 3] = (uint8_t)(int)(vals[(size_t)sy * w + sx] * 0.6);
    }
  }
  for (size_t i = 0; i < nn; i++) {
    const int sa = src[i * 4 + 3];
    if (sa == 0) continue;
    uint8_t* d = out + i * 4;
    const int da = d[3];
    const int oa = sa + da * (255 - sa) / 255;
    for (int c = 0; c < 3; c++) d[c] = (uint8_t)((src[i * 4 + c] * sa + d[c] * da * (255 - sa) / 255) / (oa > 1 ? oa : 1));
    d[3] = (uint8_t)oa;
  }
  free(vals);
  free(tmp);
  free(win);
  return 0;
}

/* makelogos.recipe_py: rgba w x h in, out w x h (may not overlap). */
FM4LOGOS_API int fm4logos_recipe(const uint8_t* rgba, int w, int h, int flags, uint8_t* out) {
  if (!rgba || !out || w <= 0 || h <= 0 || (int64_t)w * h > (1 << 26)) return 1;
  const Box box = card_box(rgba, w, h, 250);
  cut(rgba, w, h, box, out);
  clear_border(out, w, box);
  if (flags & FM4LOGOS_WHITEN) whiten(out, w, h);
  if (flags & FM4LOGOS_SHADOW) {
    uint8_t* cut_px = (uint8_t*)malloc((size_t)w * h * 4);
    if (!cut_px) return 2;
    memcpy(cut_px, out, (size_t)w * h * 4);
    const int r = shadowed(cut_px, w, h, out);
    free(cut_px);
    if (r) return r;
  }
  return 0;
}

/* -- one-level 8_8_8_8 .xds textures (xds.py) ---------------------------------------------------------------------
 * A 52-byte big-endian header: the XDK's D3DBaseTexture, its last six dwords the Xenos texture fetch constant; the
 * top level at 0x34 + its base address, rows of `pitch` texels (32-aligned), 32-aligned height, 4 KiB-aligned. */

typedef struct {
  int w, h, tiled, endian, mip_max;
  int swizzle[4];
  int64_t pitch, base, level;
} Tex;

static uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static int64_t align_up(int64_t v, int64_t a) { return (v + a - 1) / a * a; }

/* xds.Xds + check(): 0 when it is a plain 2D one-level-or-more 8_8_8_8 texture whose top level fits */
static int parse(const uint8_t* d, int64_t len, Tex* t) {
  if (!d || len < 0x34) return 1;
  const uint32_t d0 = be32(d + 0x1C), d1 = be32(d + 0x20), d2 = be32(d + 0x24), d3 = be32(d + 0x28),
                 d4 = be32(d + 0x2C), d5 = be32(d + 0x30);
  const int format = (int)(d1 & 0x3F), dimension = (int)((d5 >> 9) & 3), stacked = (int)((d1 >> 10) & 1);
  if (format != 6 && format != 14 && format != 50) return 2; /* k_8_8_8_8, _A, _AS_16_16_16_16 */
  if (dimension != 1 || stacked) return 3;
  t->tiled = (int)(d0 >> 31);
  t->endian = (int)((d1 >> 6) & 3);
  t->w = (int)(d2 & 0x1FFF) + 1;
  t->h = (int)((d2 >> 13) & 0x1FFF) + 1;
  for (int i = 0; i < 4; i++) t->swizzle[i] = (int)(((d3 >> 1) >> (3 * i)) & 7);
  t->mip_max = (int)((d4 >> 6) & 0xF);
  t->pitch = align_up((int64_t)((d0 >> 22) & 0x1FF) << 5, 32);
  t->level = align_up(t->pitch * 4 * align_up(t->h, 32), 4096);
  t->base = 0x34 + (int64_t)((d1 >> 12) << 12);
  if (t->base + t->level > len) return 4;
  return 0;
}

/* xds.tiled_offset_2d (GetTiledOffset2D), 4-byte blocks */
static int64_t tiled_offset(int64_t x, int64_t y, int64_t pitch) {
  const int log2_bpb = 2;
  pitch = align_up(pitch, 32);
  const int64_t macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (log2_bpb + 7);
  const int64_t micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bpb;
  const int64_t offset = macro + ((micro & ~(int64_t)0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~(int64_t)0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

/* the byte of the file a texel's GPU-order byte b (0..3) is in: the tiling, then the endian swap on the memory words */
static int64_t texel_byte(const Tex* t, int x, int y, int b) {
  const int64_t o = t->tiled ? tiled_offset(x, y, t->pitch) : ((int64_t)y * t->pitch + x) * 4;
  static const int swap[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {3, 2, 1, 0}, {2, 3, 0, 1}};
  return t->base + o + swap[t->endian][b];
}

/* xds.Xds.decode_rgba: wh[0], wh[1] = the size; with rgba (cap >= w * h * 4) the pixels. 0 when read. */
FM4LOGOS_API int fm4logos_decode(const uint8_t* data, int64_t len, int32_t* wh, uint8_t* rgba, int64_t cap) {
  Tex t;
  const int r = parse(data, len, &t);
  if (r) return r;
  if (wh) {
    wh[0] = t.w;
    wh[1] = t.h;
  }
  if (!rgba) return 0;
  if (cap < (int64_t)t.w * t.h * 4) return 5;
  for (int y = 0; y < t.h; y++) {
    for (int x = 0; x < t.w; x++) {
      uint8_t comp[4], *o = rgba + ((size_t)y * t.w + x) * 4;
      for (int b = 0; b < 4; b++) comp[b] = data[texel_byte(&t, x, y, b)];
      for (int i = 0; i < 4; i++) o[i] = t.swizzle[i] < 4 ? comp[t.swizzle[i]] : t.swizzle[i] == 5 ? 255 : 0;
    }
  }
  return 0;
}

/* xds.Xds.encode_rgba: the template's bytes with its one level replaced by rgba (w x h, the template's size); a
 * component no channel selects keeps the template's. Returns the length (the template's), or a negative number. */
FM4LOGOS_API int64_t fm4logos_encode(const uint8_t* tmpl, int64_t len, const uint8_t* rgba, int w, int h, uint8_t* out,
                                     int64_t cap) {
  Tex t;
  if (!rgba || !out || parse(tmpl, len, &t)) return -1;
  if (t.mip_max > 0 || t.w != w || t.h != h) return -2;
  if (cap < len) return -3;
  memcpy(out, tmpl, (size_t)len);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const uint8_t* p = rgba + ((size_t)y * w + x) * 4;
      for (int i = 0; i < 4; i++)
        if (t.swizzle[i] < 4) out[texel_byte(&t, x, y, t.swizzle[i])] = p[i];
    }
  }
  return len;
}

/* makelogos.make_py: a logo's source .xds (its top level) through the recipe into its template. Returns the length
 * (the template's), or a negative number. */
FM4LOGOS_API int64_t fm4logos_make(const uint8_t* src, int64_t slen, const uint8_t* tmpl, int64_t tlen, int flags,
                                   uint8_t* out, int64_t cap) {
  int32_t wh[2];
  if (fm4logos_decode(src, slen, wh, NULL, 0)) return -10;
  const size_t n = (size_t)wh[0] * (size_t)wh[1] * 4;
  uint8_t* a = (uint8_t*)malloc(n);
  uint8_t* b = (uint8_t*)malloc(n);
  int64_t r = -11;
  if (a && b && fm4logos_decode(src, slen, wh, a, (int64_t)n) == 0 && fm4logos_recipe(a, wh[0], wh[1], flags, b) == 0)
    r = fm4logos_encode(tmpl, tlen, b, wh[0], wh[1], out, cap);
  free(a);
  free(b);
  return r;
}

/* makelogos.recentre_py: the box of the pixels with any alpha, moved to the middle of a W x H image (the offset
 * rounded down), the rest clear. 0, or 12 when the box doesn't fit, 13 when there is none. */
static int recentre(const uint8_t* px, int w, int h, uint8_t* out, int W, int H) {
  const Box b = card_box(px, w, h, 0);
  if (b.x0 < 0) return 13;
  const int bw = b.x1 - b.x0 + 1, bh = b.y1 - b.y0 + 1;
  if (bw > W || bh > H) return 12;
  memset(out, 0, (size_t)W * H * 4);
  const int ox = (W - bw) / 2, oy = (H - bh) / 2;
  for (int y = 0; y < bh; y++)
    memcpy(out + ((size_t)(oy + y) * W + ox) * 4, px + ((size_t)(b.y0 + y) * w + b.x0) * 4, (size_t)bw * 4);
  return 0;
}

/* makelogos.part_py: the source .xds's top level through the recipe's first two steps (no whitening, no shadow),
 * moved to the middle of the template's size, into the template. Returns the length (the template's), or a negative
 * number. */
FM4LOGOS_API int64_t fm4logos_part(const uint8_t* src, int64_t slen, const uint8_t* tmpl, int64_t tlen, uint8_t* out,
                                   int64_t cap) {
  Tex t;
  int32_t wh[2];
  if (parse(tmpl, tlen, &t)) return -1;
  if (fm4logos_decode(src, slen, wh, NULL, 0)) return -10;
  const size_t n = (size_t)wh[0] * (size_t)wh[1] * 4;
  uint8_t* a = (uint8_t*)malloc(n);
  uint8_t* b = (uint8_t*)malloc(n);
  uint8_t* c = (uint8_t*)malloc((size_t)t.w * t.h * 4);
  int64_t r = -11;
  if (a && b && c && fm4logos_decode(src, slen, wh, a, (int64_t)n) == 0 && fm4logos_recipe(a, wh[0], wh[1], 0, b) == 0) {
    const int rc = recentre(b, wh[0], wh[1], c, t.w, t.h);
    r = rc ? -rc : fm4logos_encode(tmpl, tlen, c, t.w, t.h, out, cap);
  }
  free(a);
  free(b);
  free(c);
  return r;
}
