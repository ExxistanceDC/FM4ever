/* fm4newer: the slow inner loops of scripts\data\fm23car.py (the newer Forza games' cars, Forza Motorsport
 * (2023)'s car packs) and of the modules it uses, as C for FM4ever Setup's conversion.
 * scripts\data\newer_native.py binds them through ctypes when the native library (fm4native, beside fzip.py)
 * is there; the Python each replaces stays as the fallback and the reference. Each function does exactly
 * what that Python does, in the same order of floating-point operations, so both give the same bytes:
 *   - fm4newer_bcn_decode: bcn.decode (BC1 / BC3 / BC4 / BC5 / BC7 blocks to RGBA, FM2023's .swatchbin textures);
 *   - fm4newer_dxt5: model3car.dxt5_blocks and anark.xds_dxt5's blocks (_bc3_alpha + _bc1_colour per block);
 *   - fm4newer_nearest_tris: fm23car's Source.sticker_shading nearest (closest_on_tri over a part's triangles);
 *   - fm4newer_resample: anark.resample (bilinear, premultiplied while filtering);
 *   - fm4newer_value_noise, fm4newer_box_blur, fm4newer_damage_texels: damage_sheet's _value_noise (its random
 *     grid made by Python's random), _box_blur and the per-texel loop (lerp_q, the alpha, the report's histogram);
 *   - fm4newer_decal_pixels: decal_pixels over texel_rgba's samplers (label, gauge, perforated pictures);
 *   - fm4newer_fill_opaque: fill_opaque (UV triangles grown into the outside sheet: factory stripes, accent cells);
 *   - fm4newer_cover_probe: build_models' stripe_schemes off_shared test (a face's livery UVs on the opaque fill);
 *   - fm4newer_weave_sums: source_weave's area-weighted sums (SOURCE_FIRST carbon);
 *   - fm4newer_metal_badge: Source.metal_badges' picture (a badge's metal parts, its rmao's green, in one colour);
 *   - fm4newer_mesh_normals: Source.load's FM2023 vertex normals of a mesh in FM4's axes (SOURCE_FIRST).
 *
 * Plain portable C99: no Python headers, no platform APIs. Python floats are IEEE doubles and Python evaluates
 * left to right without fused multiply-adds; FP_CONTRACT is off here (and the build passes -ffp-contract=off), so
 * every expression rounds as the Python one does. Python's x ** 2.0 is the C library's pow (not x * x: the two
 * differ in the last bit now and then), called here through a pointer so the compiler can't turn it into x * x;
 * Python's round() is round-half-even (rint in the default rounding mode); int() truncates (a C cast); min() /
 * max() keep the first argument on a tie (py_min / py_max). */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4NEWER_API __declspec(dllexport)
#else
#define FM4NEWER_API __attribute__((visibility("default")))
#endif

/* The interface version: newer_native.py checks it before use. */
#define FM4NEWER_VERSION 4

FM4NEWER_API int fm4newer_version(void) { return FM4NEWER_VERSION; }

/* the C library's pow, as Python's float ** calls it (float_pow: pow(|x|, y), negated for an odd integer y) */
static double (*volatile crt_pow)(double, double) = pow;
static double py_pow2(double x) { return crt_pow(x < 0 ? -x : x, 2.0); }
static double py_min(double a, double b) { return b < a ? b : a; }
static double py_max(double a, double b) { return b > a ? b : a; }
/* Python's round(x) of a float: round half to even (an integer, here a double holding it) */
static double py_round(double x) { return nearbyint(x); }

/* ------------------------------------------------------------------------------------------- bcn.decode */

static void bc565(unsigned c, int* rgb) {
  const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
  rgb[0] = (r << 3) | (r >> 2);
  rgb[1] = (g << 2) | (g >> 4);
  rgb[2] = (b << 3) | (b >> 2);
}

static unsigned le16(const uint8_t* p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const uint8_t* p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }

/* bcn._bc1_colours: px = 16 RGBA */
static void bc1_colours(const uint8_t* block, int opaque_only, uint8_t px[16][4]) {
  const unsigned c0 = le16(block), c1 = le16(block + 2);
  const uint32_t bits = le32(block + 4);
  int a[3], b[3], cols[4][4], k, i;
  bc565(c0, a);
  bc565(c1, b);
  for (k = 0; k < 3; ++k) {
    cols[0][k] = a[k];
    cols[1][k] = b[k];
  }
  cols[0][3] = cols[1][3] = 255;
  if (c0 > c1 || opaque_only) {
    for (k = 0; k < 3; ++k) {
      cols[2][k] = (2 * a[k] + b[k]) / 3;
      cols[3][k] = (a[k] + 2 * b[k]) / 3;
    }
    cols[2][3] = cols[3][3] = 255;
  } else {
    for (k = 0; k < 3; ++k) {
      cols[2][k] = (a[k] + b[k]) / 2;
      cols[3][k] = 0;
    }
    cols[2][3] = 255;
    cols[3][3] = 0;
  }
  for (i = 0; i < 16; ++i) {
    const int j = (int)((bits >> (2 * i)) & 3);
    for (k = 0; k < 4; ++k) px[i][k] = (uint8_t)cols[j][k];
  }
}

/* bcn._bc4_values */
static void bc4_values(const uint8_t* block, int v16[16]) {
  const int a0 = block[0], a1 = block[1];
  uint64_t bits = 0;
  int v[8], k, i;
  for (k = 0; k < 6; ++k) bits |= (uint64_t)block[2 + k] << (8 * k);
  v[0] = a0;
  v[1] = a1;
  if (a0 > a1) {
    for (k = 1; k < 7; ++k) v[1 + k] = ((7 - k) * a0 + k * a1) / 7;
  } else {
    for (k = 1; k < 5; ++k) v[1 + k] = ((5 - k) * a0 + k * a1) / 5;
    v[6] = 0;
    v[7] = 255;
  }
  for (i = 0; i < 16; ++i) v16[i] = v[(bits >> (3 * i)) & 7];
}

/* BC7 (bcn._bc7_block) */
static const int kModes[8][10] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0},
                                  {3, 6, 0, 0, 5, 0, 0, 0, 2, 0}, {2, 6, 0, 0, 7, 0, 1, 0, 2, 0},
                                  {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                  {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};
static const int kW2[4] = {0, 21, 43, 64};
static const int kW3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
static const int kW4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
static const uint16_t kP2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8,
    0xFF00, 0xFFF0, 0xF000, 0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110,
    0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C, 0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696,
    0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660, 0x0272, 0x04E4, 0x4E40, 0x2720,
    0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22};
static const uint8_t kA2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8, 2,  2, 8,
                                8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2, 8,  2, 2,
                                2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2, 15};
static const uint8_t kA3A[64] = {3, 3,  15, 15, 8,  3, 15, 15, 8,  8,  6,  6,  6,  5,  3,  3, 3,  3,  8,  15, 3, 3,
                                 6, 10, 5,  8,  8,  6, 8,  5,  15, 15, 8,  15, 3,  5,  6,  10, 8, 15, 15, 3,  15, 5,
                                 15, 15, 15, 15, 3, 15, 5,  5,  5,  8,  5,  10, 5,  10, 8,  13, 15, 12, 3, 3};
static const uint8_t kA3B[64] = {15, 8,  8,  3,  15, 15, 3,  8,  15, 15, 15, 15, 15, 15, 15, 8,  15, 8,  15, 3,  15, 8,
                                 15, 8,  3,  15, 6,  10, 15, 15, 10, 8,  15, 3,  15, 10, 10, 8,  9,  10, 6,  15, 8,  15,
                                 3,  6,  6,  8,  15, 3,  15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8};
static const uint32_t kP3[64] = {
    0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050,
    0xAA550000, 0xAA555500, 0xAAAA5500, 0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250,
    0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040, 0xA4A45000, 0x1A1A0500,
    0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200,
    0xA9A58000, 0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50,
    0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0, 0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600,
    0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414, 0x96960000,
    0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254};

typedef struct {
  const uint8_t* b;
  int pos;
} Bits;

/* `n` bits from the 128-bit little-endian block at pos (bits past the end read as 0, as Python's shift does) */
static int take(Bits* s, int n) {
  int v = 0, k;
  for (k = 0; k < n; ++k) {
    const int at = s->pos + k;
    if (at < 128 && (s->b[at >> 3] >> (at & 7)) & 1) v |= 1 << k;
  }
  s->pos += n;
  return v;
}

static int expand(int v, int n) {
  v <<= 8 - n;
  return v | (v >> n);
}

static void bc7_block(const uint8_t* block, uint8_t px[16][4]) {
  Bits s;
  int mode = 0, ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2, part, rot, isel, ep[6][4], e, ch, cbits, abits, i;
  int sub[16], anchors[3], nanch, idx[16], idx2[16];
  const int *w1, *w2;
  while (mode < 8 && !((block[0] >> mode) & 1)) ++mode;
  if (mode == 8) {
    memset(px, 0, 16 * 4);
    return;
  }
  s.b = block;
  s.pos = mode + 1;
  ns = kModes[mode][0], pb = kModes[mode][1], rb = kModes[mode][2], isb = kModes[mode][3], cb = kModes[mode][4];
  ab = kModes[mode][5], epb = kModes[mode][6], spb = kModes[mode][7], ib = kModes[mode][8], ib2 = kModes[mode][9];
  part = take(&s, pb);
  rot = take(&s, rb);
  isel = take(&s, isb);
  for (ch = 0; ch < 3; ++ch)
    for (e = 0; e < 2 * ns; ++e) ep[e][ch] = take(&s, cb);
  for (e = 0; e < 2 * ns; ++e) ep[e][3] = ab ? take(&s, ab) : 255;
  cbits = cb;
  abits = ab;
  if (epb) {
    for (e = 0; e < 2 * ns; ++e) {
      const int p = take(&s, 1);
      for (ch = 0; ch < (ab ? 4 : 3); ++ch) ep[e][ch] = (ep[e][ch] << 1) | p;
    }
    cbits += 1;
    abits += ab ? 1 : 0;
  } else if (spb) {
    int si;
    for (si = 0; si < ns; ++si) {
      const int p = take(&s, 1);
      for (e = 2 * si; e <= 2 * si + 1; ++e)
        for (ch = 0; ch < (ab ? 4 : 3); ++ch) ep[e][ch] = (ep[e][ch] << 1) | p;
    }
    cbits += 1;
    abits += ab ? 1 : 0;
  }
  for (e = 0; e < 2 * ns; ++e) {
    for (ch = 0; ch < 3; ++ch) ep[e][ch] = expand(ep[e][ch], cbits);
    if (ab) ep[e][3] = expand(ep[e][3], abits);
  }
  if (ns == 1) {
    for (i = 0; i < 16; ++i) sub[i] = 0;
    anchors[0] = 0, nanch = 1;
  } else if (ns == 2) {
    for (i = 0; i < 16; ++i) sub[i] = (kP2[part] >> i) & 1;
    anchors[0] = 0, anchors[1] = kA2[part], nanch = 2;
  } else {
    for (i = 0; i < 16; ++i) sub[i] = (int)((kP3[part] >> (2 * i)) & 3);
    anchors[0] = 0, anchors[1] = kA3A[part], anchors[2] = kA3B[part], nanch = 3;
  }
  for (i = 0; i < 16; ++i) {
    int k, is_anchor = 0;
    for (k = 0; k < nanch; ++k) is_anchor |= anchors[k] == i;
    idx[i] = take(&s, is_anchor ? ib - 1 : ib);
  }
  if (ib2)
    for (i = 0; i < 16; ++i) idx2[i] = take(&s, i == 0 ? ib2 - 1 : ib2);
  w1 = ib == 2 ? kW2 : ib == 3 ? kW3 : kW4;
  w2 = ib2 == 2 ? kW2 : ib2 == 3 ? kW3 : kW4;
  for (i = 0; i < 16; ++i) {
    const int* e0 = ep[2 * sub[i]];
    const int* e1 = ep[2 * sub[i] + 1];
    int wc, wa, c[4], t;
    if (!ib2) wc = wa = w1[idx[i]];
    else if (isel) wc = w2[idx2[i]], wa = w1[idx[i]];
    else wc = w1[idx[i]], wa = w2[idx2[i]];
    for (ch = 0; ch < 3; ++ch) c[ch] = ((64 - wc) * e0[ch] + wc * e1[ch] + 32) >> 6;
    c[3] = ((64 - wa) * e0[3] + wa * e1[3] + 32) >> 6;
    if (rot) {
      t = c[rot - 1];
      c[rot - 1] = c[3];
      c[3] = t;
    }
    for (ch = 0; ch < 4; ++ch) px[i][ch] = (uint8_t)c[ch];
  }
}

/* bcn.decode: fmt 0 bc1, 1 bc3, 2 bc4, 3 bc5, 4 bc7; out width * height * 4. -1 (nothing written): data shorter
 * than the blocks (the Python's slices would shorten), an unknown format or size. */
FM4NEWER_API int fm4newer_bcn_decode(const uint8_t* data, size_t n, int fmt, int width, int height, uint8_t* out) {
  static const int kBytes[5] = {8, 16, 8, 16, 16};
  int bw, bh, bx, by, i, k;
  size_t o = 0;
  if (fmt < 0 || fmt > 4 || width < 0 || height < 0) return -1;
  bw = width + 3 < 4 ? 1 : (width + 3) / 4;
  bh = height + 3 < 4 ? 1 : (height + 3) / 4;
  if ((size_t)bw * (size_t)bh * (size_t)kBytes[fmt] > n) return -1;
  for (by = 0; by < bh; ++by) {
    for (bx = 0; bx < bw; ++bx) {
      uint8_t px[16][4];
      const uint8_t* blk = data + o;
      o += (size_t)kBytes[fmt];
      if (fmt == 0) {
        bc1_colours(blk, 0, px);
      } else if (fmt == 1) {
        int a[16];
        bc4_values(blk, a);
        bc1_colours(blk + 8, 1, px);
        for (i = 0; i < 16; ++i) px[i][3] = (uint8_t)a[i];
      } else if (fmt == 2) {
        int v[16];
        bc4_values(blk, v);
        for (i = 0; i < 16; ++i) px[i][0] = px[i][1] = px[i][2] = (uint8_t)v[i], px[i][3] = 255;
      } else if (fmt == 3) {
        int r[16], g[16];
        bc4_values(blk, r);
        bc4_values(blk + 8, g);
        for (i = 0; i < 16; ++i) px[i][0] = (uint8_t)r[i], px[i][1] = (uint8_t)g[i], px[i][2] = 0, px[i][3] = 255;
      } else {
        bc7_block(blk, px);
      }
      for (i = 0; i < 16; ++i) {
        const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
        if (x < width && y < height)
          for (k = 0; k < 4; ++k) out[((size_t)y * (size_t)width + (size_t)x) * 4 + (size_t)k] = px[i][k];
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------------------------- the DXT5 encoder */

/* model3car._enc565 */
static int enc565(const double* c) {
  int v[3], k;
  for (k = 0; k < 3; ++k) {
    double r = py_round(c[k]);
    int i = (int)r;
    v[k] = i < 0 ? 0 : i > 255 ? 255 : i;
  }
  return ((v[0] * 31 + 127) / 255) << 11 | ((v[1] * 63 + 127) / 255) << 5 | ((v[2] * 31 + 127) / 255);
}

/* model3car._dec565 */
static void dec565(int v, int* c) {
  const int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
  c[0] = (r << 3) | (r >> 2);
  c[1] = (g << 2) | (g >> 4);
  c[2] = (b << 3) | (b >> 2);
}

/* model3car._bc1_colour: 16 (r, g, b) ints -> 8 bytes */
static void bc1_colour(const int px[16][3], uint8_t* out) {
  const double n = 16.0;
  double mr, mg, mb, cen[16][3], xx = 0, yy = 0, zz = 0, xy = 0, xz = 0, yz = 0, ax[3], ts[16], t0, t1, lo[3], hi[3];
  double ins[3], a[3], b[3], pal[4][3];
  int sr = 0, sg = 0, sb = 0, i, j, k, it, c0, c1, p0[3], p1[3];
  uint32_t bits = 0;
  for (i = 0; i < 16; ++i) sr += px[i][0], sg += px[i][1], sb += px[i][2];
  mr = sr / n;
  mg = sg / n;
  mb = sb / n;
  for (i = 0; i < 16; ++i) {
    cen[i][0] = px[i][0] - mr;
    cen[i][1] = px[i][1] - mg;
    cen[i][2] = px[i][2] - mb;
  }
  for (i = 0; i < 16; ++i) xx += cen[i][0] * cen[i][0];
  for (i = 0; i < 16; ++i) yy += cen[i][1] * cen[i][1];
  for (i = 0; i < 16; ++i) zz += cen[i][2] * cen[i][2];
  for (i = 0; i < 16; ++i) xy += cen[i][0] * cen[i][1];
  for (i = 0; i < 16; ++i) xz += cen[i][0] * cen[i][2];
  for (i = 0; i < 16; ++i) yz += cen[i][1] * cen[i][2];
  ax[0] = ax[1] = ax[2] = 0.57735;
  for (it = 0; it < 6; ++it) {
    const double v0 = xx * ax[0] + xy * ax[1] + xz * ax[2];
    const double v1 = xy * ax[0] + yy * ax[1] + yz * ax[2];
    const double v2 = xz * ax[0] + yz * ax[1] + zz * ax[2];
    const double ln = sqrt(v0 * v0 + v1 * v1 + v2 * v2);
    if (ln < 1e-9) break;
    ax[0] = v0 / ln;
    ax[1] = v1 / ln;
    ax[2] = v2 / ln;
  }
  for (i = 0; i < 16; ++i) ts[i] = cen[i][0] * ax[0] + cen[i][1] * ax[1] + cen[i][2] * ax[2];
  t0 = t1 = ts[0];
  for (i = 1; i < 16; ++i) {
    t0 = py_min(t0, ts[i]);
    t1 = py_max(t1, ts[i]);
  }
  lo[0] = mr + ax[0] * t0, lo[1] = mg + ax[1] * t0, lo[2] = mb + ax[2] * t0;
  hi[0] = mr + ax[0] * t1, hi[1] = mg + ax[1] * t1, hi[2] = mb + ax[2] * t1;
  for (k = 0; k < 3; ++k) ins[k] = (hi[k] - lo[k]) / 32.0;
  for (k = 0; k < 3; ++k) a[k] = hi[k] - ins[k], b[k] = lo[k] + ins[k];
  c0 = enc565(a);
  c1 = enc565(b);
  if (c0 < c1) {
    const int t = c0;
    c0 = c1;
    c1 = t;
  }
  if (c0 == c1) {
    if (c0 > 0) c1 = c0 - 1;
    else c0 = 1;
  }
  dec565(c0, p0);
  dec565(c1, p1);
  for (k = 0; k < 3; ++k) {
    pal[0][k] = p0[k];
    pal[1][k] = p1[k];
    pal[2][k] = (2 * p0[k] + p1[k]) / 3.0;
    pal[3][k] = (p0[k] + 2 * p1[k]) / 3.0;
  }
  for (i = 0; i < 16; ++i) {
    double best = 1e30, d;
    int bi = 0;
    for (j = 0; j < 4; ++j) {
      if (j < 2) {
        /* the palette's two endpoints are Python ints: exact integer squares */
        const int dr = px[i][0] - (int)pal[j][0], dg = px[i][1] - (int)pal[j][1], db = px[i][2] - (int)pal[j][2];
        d = (double)(dr * dr + dg * dg + db * db);
      } else {
        d = py_pow2(px[i][0] - pal[j][0]) + py_pow2(px[i][1] - pal[j][1]) + py_pow2(px[i][2] - pal[j][2]);
      }
      if (d < best) best = d, bi = j;
    }
    bits |= (uint32_t)bi << (2 * i);
  }
  out[0] = (uint8_t)(c0 & 255), out[1] = (uint8_t)(c0 >> 8);
  out[2] = (uint8_t)(c1 & 255), out[3] = (uint8_t)(c1 >> 8);
  for (k = 0; k < 4; ++k) out[4 + k] = (uint8_t)(bits >> (8 * k));
}

/* model3car._bc3_alpha: 16 alpha values -> 8 bytes */
static void bc3_alpha(const int al[16], uint8_t* out) {
  static const double kW[8] = {1.0, 0.0, 6 / 7.0, 5 / 7.0, 4 / 7.0, 3 / 7.0, 2 / 7.0, 1 / 7.0};
  int a0 = al[0], a1 = al[0], i, j, k;
  double pal[8];
  uint64_t bits = 0;
  for (i = 1; i < 16; ++i) {
    if (al[i] > a0) a0 = al[i];
    if (al[i] < a1) a1 = al[i];
  }
  if (a0 == a1) {
    if (a0 < 255) a0 += 1;
    else a1 = 254;
  }
  for (j = 0; j < 8; ++j) pal[j] = a0 * kW[j] + a1 * (1 - kW[j]);
  for (i = 0; i < 16; ++i) {
    int bi = 0;
    double best = fabs(al[i] - pal[0]);
    for (j = 1; j < 8; ++j) {
      const double d = fabs(al[i] - pal[j]);
      if (d < best) best = d, bi = j;
    }
    bits |= (uint64_t)bi << (3 * i);
  }
  out[0] = (uint8_t)a0;
  out[1] = (uint8_t)a1;
  for (k = 0; k < 6; ++k) out[2 + k] = (uint8_t)(bits >> (8 * k));
}

/* The BC3 blocks (row-major, 16 bytes each: alpha half then colour half) of a width x height RGBA image (both
 * multiples of 4): model3car.dxt5_blocks (square) and anark.xds_dxt5's loop. -1: a size it doesn't take. */
FM4NEWER_API int fm4newer_dxt5(const uint8_t* rgba, size_t n, int width, int height, uint8_t* out) {
  int wb, hb, bx, by, i, j;
  if (width <= 0 || height <= 0 || width % 4 || height % 4 || (size_t)width * (size_t)height * 4 > n) return -1;
  wb = width / 4;
  hb = height / 4;
  for (by = 0; by < hb; ++by) {
    for (bx = 0; bx < wb; ++bx) {
      int px[16][3], al[16];
      uint8_t* o = out + ((size_t)by * (size_t)wb + (size_t)bx) * 16;
      for (j = 0; j < 4; ++j) {
        const uint8_t* row = rgba + (((size_t)by * 4 + (size_t)j) * (size_t)width + (size_t)bx * 4) * 4;
        for (i = 0; i < 4; ++i) {
          px[j * 4 + i][0] = row[4 * i];
          px[j * 4 + i][1] = row[4 * i + 1];
          px[j * 4 + i][2] = row[4 * i + 2];
          al[j * 4 + i] = row[4 * i + 3];
        }
      }
      bc3_alpha(al, o);
      bc1_colour(px, o + 8);
    }
  }
  return 0;
}

/* ------------------------------------------------------------------------- sticker_shading's nearest */

static void vsub3(const double* a, const double* b, double* o) {
  o[0] = a[0] - b[0];
  o[1] = a[1] - b[1];
  o[2] = a[2] - b[2];
}
static double dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* fm23car.closest_on_tri: q (the closest point) and w (barycentric weights); 0, or -1 where the Python divides by
 * zero (and raises): a degenerate triangle */
static int closest_on_tri(const double* p, const double* tri, double* q, double* w) {
  const double *a = tri, *b = tri + 3, *c = tri + 6;
  double ab[3], ac[3], ap[3], bp[3], cp[3], d1, d2, d3, d4, d5, d6, vc, vb, va, v, ww, den;
  int i;
  vsub3(b, a, ab);
  vsub3(c, a, ac);
  vsub3(p, a, ap);
  d1 = dot3(ab, ap);
  d2 = dot3(ac, ap);
  if (d1 <= 0 && d2 <= 0) {
    memcpy(q, a, 3 * sizeof(double));
    w[0] = 1.0, w[1] = 0.0, w[2] = 0.0;
    return 0;
  }
  vsub3(p, b, bp);
  d3 = dot3(ab, bp);
  d4 = dot3(ac, bp);
  if (d3 >= 0 && d4 <= d3) {
    memcpy(q, b, 3 * sizeof(double));
    w[0] = 0.0, w[1] = 1.0, w[2] = 0.0;
    return 0;
  }
  vc = d1 * d4 - d3 * d2;
  if (vc <= 0 && d1 >= 0 && d3 <= 0) {
    if (d1 - d3 == 0) return -1;
    v = d1 / (d1 - d3);
    for (i = 0; i < 3; ++i) q[i] = a[i] + v * ab[i];
    w[0] = 1 - v, w[1] = v, w[2] = 0.0;
    return 0;
  }
  vsub3(p, c, cp);
  d5 = dot3(ab, cp);
  d6 = dot3(ac, cp);
  if (d6 >= 0 && d5 <= d6) {
    memcpy(q, c, 3 * sizeof(double));
    w[0] = 0.0, w[1] = 0.0, w[2] = 1.0;
    return 0;
  }
  vb = d5 * d2 - d1 * d6;
  if (vb <= 0 && d2 >= 0 && d6 <= 0) {
    if (d2 - d6 == 0) return -1;
    ww = d2 / (d2 - d6);
    for (i = 0; i < 3; ++i) q[i] = a[i] + ww * ac[i];
    w[0] = 1 - ww, w[1] = 0.0, w[2] = ww;
    return 0;
  }
  va = d3 * d6 - d5 * d4;
  if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
    if ((d4 - d3) + (d5 - d6) == 0) return -1;
    ww = (d4 - d3) / ((d4 - d3) + (d5 - d6));
    for (i = 0; i < 3; ++i) q[i] = b[i] + ww * (c[i] - b[i]);
    w[0] = 0.0, w[1] = 1 - ww, w[2] = ww;
    return 0;
  }
  if (va + vb + vc == 0) return -1;
  den = 1.0 / (va + vb + vc);
  v = vb * den;
  ww = vc * den;
  for (i = 0; i < 3; ++i) q[i] = a[i] + ab[i] * v + ac[i] * ww;
  w[0] = 1 - v - ww, w[1] = v, w[2] = ww;
  return 0;
}

/* sticker_shading's nearest(part, p) for np points over one part's nt triangles (cent: their centroids, 3 doubles
 * each; tris: their corners, 9 each, in the part's list order): best[k] the index of the nearest (-1: none within
 * the 0.5 box), dist[k] its squared distance, w[3k..] its barycentric weights. */
FM4NEWER_API int fm4newer_nearest_tris(const double* cent, const double* tris, int64_t nt, const double* pts, int64_t np,
                                       int64_t* best, double* dist, double* w) {
  int64_t k, g;
  for (k = 0; k < np; ++k) {
    const double* p = pts + 3 * k;
    int64_t bi = -1;
    double bd = 0, bw[3] = {0, 0, 0};
    for (g = 0; g < nt; ++g) {
      const double* c = cent + 3 * g;
      double q[3], ww[3], dq[3], d;
      if (fabs(c[0] - p[0]) > 0.5 || fabs(c[1] - p[1]) > 0.5 || fabs(c[2] - p[2]) > 0.5) continue;
      if (closest_on_tri(p, tris + 9 * g, q, ww) != 0) return -1; /* the Python raises: it runs instead */
      vsub3(q, p, dq);
      d = dot3(dq, dq);
      if (bi < 0 || d < bd) {
        bi = g;
        bd = d;
        memcpy(bw, ww, sizeof(bw));
      }
    }
    best[k] = bi;
    dist[k] = bd;
    memcpy(w + 3 * k, bw, sizeof(bw));
  }
  return 0;
}

/* ------------------------------------------------------------------------------------ anark.resample */

FM4NEWER_API int fm4newer_resample(const uint8_t* src, size_t n, int w, int h, int nw, int nh, uint8_t* out) {
  int x, y;
  if (w <= 0 || h <= 0 || nw <= 0 || nh <= 0 || (size_t)w * (size_t)h * 4 > n) return -1;
  memset(out, 0, (size_t)nw * (size_t)nh * 4);
  for (y = 0; y < nh; ++y) {
    const double fy = (y + 0.5) * h / nh - 0.5;
    const int fl = (int)floor(fy);
    const int y0 = h - 1 < (0 > fl ? 0 : fl) ? h - 1 : (0 > fl ? 0 : fl);
    const int y1 = h - 1 < y0 + 1 ? h - 1 : y0 + 1;
    const double ay = py_min(1.0, py_max(0.0, fy - y0));
    for (x = 0; x < nw; ++x) {
      const double fx = (x + 0.5) * w / nw - 0.5;
      const int flx = (int)floor(fx);
      const int x0 = w - 1 < (0 > flx ? 0 : flx) ? w - 1 : (0 > flx ? 0 : flx);
      const int x1 = w - 1 < x0 + 1 ? w - 1 : x0 + 1;
      const double ax = py_min(1.0, py_max(0.0, fx - x0));
      const int xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
      const double wt[4] = {(1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay};
      double acc[4] = {0.0, 0.0, 0.0, 0.0};
      int t;
      for (t = 0; t < 4; ++t) {
        const uint8_t* s;
        double a;
        if (wt[t] <= 0.0) continue;
        s = src + ((size_t)ys[t] * (size_t)w + (size_t)xs[t]) * 4;
        a = s[3] * wt[t];
        acc[0] += s[0] * a;
        acc[1] += s[1] * a;
        acc[2] += s[2] * a;
        acc[3] += a;
      }
      if (acc[3] > 1e-6) {
        uint8_t* o = out + ((size_t)y * (size_t)nw + (size_t)x) * 4;
        int k;
        for (k = 0; k < 3; ++k) {
          const int v = (int)(acc[k] / acc[3] + 0.5);
          o[k] = (uint8_t)(v < 255 ? v : 255);
        }
        {
          const int v = (int)(acc[3] + 0.5);
          o[3] = (uint8_t)(v < 255 ? v : 255);
        }
      }
    }
  }
  return 0;
}

/* --------------------------------------------------------------------------------------- damage_sheet */

/* _value_noise(q, period, rng) given its grid (g * g values, g = q // period, as rng.random() made them) */
FM4NEWER_API int fm4newer_value_noise(const double* grid, int q, int period, double* out) {
  int x, y;
  const int g = q / period;
  if (q <= 0 || period <= 0 || g <= 0) return -1;
  for (y = 0; y < q; ++y) {
    const double fy = (double)y / period;
    const int y0 = (int)fy;
    double ty = fy - y0;
    const int r0 = (y0 % g) * g, r1 = ((y0 + 1) % g) * g;
    ty = ty * ty * (3 - 2 * ty);
    for (x = 0; x < q; ++x) {
      const double fx = (double)x / period;
      const int x0 = (int)fx;
      double tx = fx - x0, top, bot;
      const int a = x0 % g, b = (x0 + 1) % g;
      tx = tx * tx * (3 - 2 * tx);
      top = grid[r0 + a] + (grid[r0 + b] - grid[r0 + a]) * tx;
      bot = grid[r1 + a] + (grid[r1 + b] - grid[r1 + a]) * tx;
      out[(size_t)y * (size_t)q + (size_t)x] = top + (bot - top) * ty;
    }
  }
  return 0;
}

/* _box_blur(img, q, r) */
FM4NEWER_API int fm4newer_box_blur(const double* img, int q, int r, double* out) {
  double *tmp, *pre;
  int x, y;
  if (q <= 0 || r < 0) return -1;
  tmp = (double*)malloc((size_t)q * (size_t)q * sizeof(double));
  pre = (double*)malloc(((size_t)q + 1) * sizeof(double));
  if (!tmp || !pre) {
    free(tmp);
    free(pre);
    return -1;
  }
  for (y = 0; y < q; ++y) {
    pre[0] = 0.0;
    for (x = 0; x < q; ++x) pre[x + 1] = pre[x] + img[(size_t)y * q + x];
    for (x = 0; x < q; ++x) {
      const int a = x - r > 0 ? x - r : 0, b = x + r + 1 < q ? x + r + 1 : q;
      tmp[(size_t)y * q + x] = (pre[b] - pre[a]) / (b - a);
    }
  }
  for (x = 0; x < q; ++x) {
    pre[0] = 0.0;
    for (y = 0; y < q; ++y) pre[y + 1] = pre[y] + tmp[(size_t)y * q + x];
    for (y = 0; y < q; ++y) {
      const int a = y - r > 0 ? y - r : 0, b = y + r + 1 < q ? y + r + 1 : q;
      out[(size_t)y * q + x] = (pre[b] - pre[a]) / (b - a);
    }
  }
  free(tmp);
  free(pre);
  return 0;
}

/* lerp_q(img, x, y) */
static double lerp_q(const double* img, int q, int f, int x, int y) {
  const double fx = py_min(q - 1.0, py_max(0.0, (x + 0.5) / f - 0.5));
  const double fy = py_min(q - 1.0, py_max(0.0, (y + 0.5) / f - 0.5));
  const int x0 = (int)fx, y0 = (int)fy;
  const int x1 = q - 1 < x0 + 1 ? q - 1 : x0 + 1, y1 = q - 1 < y0 + 1 ? q - 1 : y0 + 1;
  const double tx = fx - x0, ty = fy - y0;
  const double top = img[(size_t)y0 * q + x0] + (img[(size_t)y0 * q + x1] - img[(size_t)y0 * q + x0]) * tx;
  const double bot = img[(size_t)y1 * q + x0] + (img[(size_t)y1 * q + x1] - img[(size_t)y1 * q + x0]) * tx;
  return top + (bot - top) * ty;
}

/* damage_sheet's texel loop: every paint texel's grey (out's RGB) and alpha (alpha[]) from the quarter-resolution
 * grey_q / al_q (q = s / f). */
FM4NEWER_API int fm4newer_damage_texels(const uint8_t* paint, int s, int f, const double* grey_q, const double* al_q,
                                        uint8_t* out, uint8_t* alpha) {
  int x, y;
  const int q = s / f;
  if (s <= 0 || f <= 0 || q <= 0) return -1;
  for (y = 0; y < s; ++y) {
    const size_t o = (size_t)y * (size_t)s;
    for (x = 0; x < s; ++x) {
      if (paint[o + x]) {
        const int g = (int)lerp_q(grey_q, q, f, x, y);
        uint8_t* p = out + 4 * (o + x);
        p[0] = (uint8_t)g;
        p[1] = p[2] = (uint8_t)(g - 2 > 0 ? g - 2 : 0);
        alpha[o + x] = (uint8_t)(int)(255 * lerp_q(al_q, q, f, x, y));
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------------------------- decal_pixels */

/* One of texel_rgba's samplers: a picture (px: sw x sh RGBA) read at the decal's texel grid (tw x th), or, with
 * px NULL, one colour everywhere (a flat library texture's mean, or white). */
typedef struct {
  const uint8_t* px;
  int sw, sh;
  int c[4];
} Sampler;

static void sample(const Sampler* s, int tw, int th, int x, int y, int* c) {
  size_t o;
  if (!s->px) {
    c[0] = s->c[0], c[1] = s->c[1], c[2] = s->c[2], c[3] = s->c[3];
    return;
  }
  x = tw - 1 < (x > 0 ? x : 0) ? tw - 1 : (x > 0 ? x : 0);
  y = th - 1 < (y > 0 ? y : 0) ? th - 1 : (y > 0 ? y : 0);
  x = (int)((int64_t)x * s->sw / tw);
  y = (int)((int64_t)y * s->sh / th);
  o = ((size_t)y * (size_t)s->sw + (size_t)x) * 4;
  c[0] = s->px[o], c[1] = s->px[o + 1], c[2] = s->px[o + 2], c[3] = s->px[o + 3];
}

static int sampled_alpha(const Sampler* base, const Sampler* mask, int tw, int th, int x, int y) {
  int b[4], m[4];
  sample(mask, tw, th, x, y, m);
  sample(base, tw, th, x, y, b);
  return m[0] * b[3] / 255;
}

/* texel_rgba's function for one texel (kind 0 label, 1 gauge, 2 perforated) */
static void texel(int kind, const Sampler* base, const Sampler* mask, const Sampler* emis, const int* lut, int emboss,
                  int tw, int th, int x, int y, int f, int* c) {
  static const int kHole[3] = {14, 12, 12}; /* fm23car.HOLE_DARK */
  int b[4], k;
  sample(base, tw, th, x, y, b);
  if (kind == 1) {
    int e[4];
    sample(emis, tw, th, x, y, e);
    for (k = 0; k < 3; ++k) c[k] = b[k] + e[k] < 255 ? b[k] + e[k] : 255;
    c[3] = 255;
    return;
  }
  if (kind == 2) {
    const double a = b[3] / 255.0;
    for (k = 0; k < 3; ++k) c[k] = (int)py_round(lut[256 * k + b[k]] * a + kHole[k] * (1 - a));
    c[3] = 0;
    return;
  }
  for (k = 0; k < 3; ++k) c[k] = lut[256 * k + b[k]];
  if (emboss) {
    const double d = (sampled_alpha(base, mask, tw, th, x - f, y - f) - sampled_alpha(base, mask, tw, th, x + f, y + f)) / 255.0;
    for (k = 0; k < 3; ++k) {
      const int v = (int)py_round(c[k] + 40 * d); /* fm23car.EMBOSS */
      c[k] = v < 0 ? 0 : v > 255 ? 255 : v;
    }
  }
  c[3] = sampled_alpha(base, mask, tw, th, x, y);
}

/* decal_pixels: the w x h texels (each the mean of n x n samples, n = min(f, 4)) from (x0, y0) of a decal style's
 * picture, reduced f times, into out (RGBA). Samplers: px / its byte count / sw / sh, or px NULL and the colour c. */
FM4NEWER_API int fm4newer_decal_pixels(int kind, const uint8_t* base_px, size_t base_n, int base_w, int base_h,
                                       const int32_t* base_c, const uint8_t* mask_px, size_t mask_n, int mask_w,
                                       int mask_h, const int32_t* mask_c, const uint8_t* emis_px, size_t emis_n,
                                       int emis_w, int emis_h, const int32_t* emis_c, const int32_t* lut, int emboss,
                                       int tw, int th, int x0, int y0, int w, int h, int f, uint8_t* out) {
  Sampler s[3];
  const uint8_t* pxs[3] = {base_px, mask_px, emis_px};
  const size_t ns[3] = {base_n, mask_n, emis_n};
  const int ws[3] = {base_w, mask_w, emis_w}, hs[3] = {base_h, mask_h, emis_h};
  const int32_t* cs[3] = {base_c, mask_c, emis_c};
  int offs[4], n, i, j, k, t, dx, dy;
  if (kind < 0 || kind > 2 || tw <= 0 || th <= 0 || w < 0 || h < 0 || f < 1) return -1;
  for (t = 0; t < 3; ++t) {
    s[t].px = pxs[t];
    s[t].sw = ws[t];
    s[t].sh = hs[t];
    if (pxs[t] && (ws[t] <= 0 || hs[t] <= 0 || (size_t)ws[t] * (size_t)hs[t] * 4 > ns[t])) return -1;
    for (k = 0; k < 4; ++k) s[t].c[k] = cs[t] ? cs[t][k] : 255;
  }
  n = f < 4 ? f : 4;
  for (k = 0; k < n; ++k) offs[k] = (int)((k + 0.5) * f / n);
  for (j = 0; j < h; ++j) {
    for (i = 0; i < w; ++i) {
      int64_t acc[4] = {0, 0, 0, 0};
      uint8_t* o = out + ((size_t)j * (size_t)w + (size_t)i) * 4;
      for (dy = 0; dy < n; ++dy) {
        for (dx = 0; dx < n; ++dx) {
          int c[4];
          texel(kind, &s[0], &s[1], &s[2], lut, emboss, tw, th, x0 + i * f + offs[dx], y0 + j * f + offs[dy], f, c);
          for (k = 0; k < 4; ++k) acc[k] += c[k];
        }
      }
      for (k = 0; k < 4; ++k) o[k] = (uint8_t)(int)py_round((double)acc[k] / (n * n));
    }
  }
  return 0;
}

/* damage_sheet's last loop and its report's histogram: every paint texel's alpha into out, and hist[b] (b < 8)
 * the count of paint texels on the charts (cm, q x q) whose alpha // 32 (at most 7) is b. */
FM4NEWER_API int fm4newer_damage_alpha(const uint8_t* paint, const uint8_t* alpha, const uint8_t* cm, int s, int f,
                                       uint8_t* out, int64_t* hist) {
  size_t j;
  const int q = s / f;
  if (s <= 0 || f <= 0 || q <= 0) return -1;
  for (j = 0; j < (size_t)s * (size_t)s; ++j) {
    if (paint[j]) out[4 * j + 3] = alpha[j];
  }
  if (hist) {
    int b;
    for (b = 0; b < 8; ++b) hist[b] = 0;
    for (j = 0; j < (size_t)s * (size_t)s; ++j) {
      const size_t yy = j / (size_t)s, xx = j % (size_t)s;
      if (paint[j] && cm[(yy / (size_t)f) * (size_t)q + xx / (size_t)f]) {
        const int bin = alpha[j] / 32;
        ++hist[bin < 7 ? bin : 7];
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------------------ the outside sheet's opaque fill */

/* fill_opaque(img, size, tris, rgba, grow): uv n x 6 doubles (u0 v0 u1 v1 u2 v2, 0..1), img size x size RGBA. A texel
 * takes rgba when its centre is inside the triangle (the area's sign) or within grow of an edge segment. Declines (1)
 * a non-finite corner or grow, where Python's int() would raise. */
FM4NEWER_API int fm4newer_fill_opaque(const double* uv, int64_t n, int size, const uint8_t* rgba, double grow,
                                      uint8_t* img) {
  int64_t k;
  const double g2 = grow * grow;
  if (size <= 0 || n < 0 || (n > 0 && !uv) || !rgba || !img || !isfinite(grow)) return 1;
  for (k = 0; k < 6 * n; ++k) {
    if (!isfinite(uv[k])) return 1;
  }
  for (k = 0; k < n; ++k) {
    const double* q = uv + 6 * k;
    double px[3], py[3], ax[3], ay[3], ex[3], ey[3], l2[3], mn, mx, area, sign;
    int64_t x0, x1, y0, y1, x, y;
    int i;
    for (i = 0; i < 3; ++i) {
      px[i] = q[2 * i] * size;
      py[i] = q[2 * i + 1] * size;
    }
    mn = py_min(py_min(px[0], px[1]), px[2]);
    mx = py_max(py_max(px[0], px[1]), px[2]);
    x0 = (int64_t)(mn - grow - 1);
    if (x0 < 0) x0 = 0;
    x1 = (int64_t)(mx + grow + 1);
    if (x1 > size - 1) x1 = size - 1;
    mn = py_min(py_min(py[0], py[1]), py[2]);
    mx = py_max(py_max(py[0], py[1]), py[2]);
    y0 = (int64_t)(mn - grow - 1);
    if (y0 < 0) y0 = 0;
    y1 = (int64_t)(mx + grow + 1);
    if (y1 > size - 1) y1 = size - 1;
    area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
    sign = area >= 0 ? 1.0 : -1.0;
    for (i = 0; i < 3; ++i) {
      const int j = (i + 1) % 3;
      ax[i] = px[i];
      ay[i] = py[i];
      ex[i] = px[j] - px[i];
      ey[i] = py[j] - py[i];
      l2[i] = ex[i] * ex[i] + ey[i] * ey[i];
    }
    for (y = y0; y <= y1; ++y) {
      const double cy = (double)y + 0.5;
      for (x = x0; x <= x1; ++x) {
        const double cx = (double)x + 0.5;
        int inside = 1;
        for (i = 0; i < 3; ++i) {
          if (!(sign * (ex[i] * (cy - ay[i]) - ey[i] * (cx - ax[i])) >= 0.0)) {
            inside = 0;
            break;
          }
        }
        if (!inside) {
          int near = 0;
          for (i = 0; i < 3; ++i) {
            double t = l2[i] > 0 ? ((cx - ax[i]) * ex[i] + (cy - ay[i]) * ey[i]) / l2[i] : 0.0, dx, dy;
            t = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
            dx = cx - (ax[i] + t * ex[i]);
            dy = cy - (ay[i] + t * ey[i]);
            if (dx * dx + dy * dy <= g2) {
              near = 1;
              break;
            }
          }
          if (!near) continue;
        }
        memcpy(img + ((size_t)y * (size_t)size + (size_t)x) * 4, rgba, 4);
      }
    }
  }
  return 0;
}

/* build_models' stripe_schemes off_shared test: uv n x 6 doubles (a face's livery UVs on the sheet, 0..1), cover size x
 * size RGBA (fill_opaque's), out n bytes: 1 where a corner, an edge's middle or the centre lies in 0..1 on a texel whose
 * alpha is not 0, else 0. Declines (1) a non-finite corner. */
FM4NEWER_API int fm4newer_cover_probe(const double* uv, int64_t n, int size, const uint8_t* cover, uint8_t* out) {
  int64_t k;
  if (size <= 0 || n < 0 || (n > 0 && (!uv || !out)) || !cover) return 1;
  for (k = 0; k < 6 * n; ++k) {
    if (!isfinite(uv[k])) return 1;
  }
  for (k = 0; k < n; ++k) {
    const double* q = uv + 6 * k;
    double pu[7], pv[7];
    int i, hit = 0;
    for (i = 0; i < 3; ++i) {
      const int j = (i + 1) % 3;
      pu[i] = q[2 * i];
      pv[i] = q[2 * i + 1];
      pu[3 + i] = (q[2 * i] + q[2 * j]) / 2;
      pv[3 + i] = (q[2 * i + 1] + q[2 * j + 1]) / 2;
    }
    /* sum(c[k] for c in liv) / 3: Python's sum starts at 0 (0 + a is a), then left to right */
    pu[6] = ((q[0] + q[2]) + q[4]) / 3;
    pv[6] = ((q[1] + q[3]) + q[5]) / 3;
    for (i = 0; i < 7 && !hit; ++i) {
      if (0.0 <= pu[i] && pu[i] < 1.0 && 0.0 <= pv[i] && pv[i] < 1.0) {
        const size_t yy = (size_t)(int64_t)(pv[i] * size), xx = (size_t)(int64_t)(pu[i] * size);
        if (cover[(yy * (size_t)size + xx) * 4 + 3]) hit = 1;
      }
    }
    out[k] = (uint8_t)hit;
  }
  return 0;
}

/* source_weave's sums over its triangles (forged ones left out by the caller): area[k] (Tri.area) and scale[k] (the
 * instance's PARAM_UV_SCALE, 50 when unset): out[0] = the areas' sum, out[1] = sum of area * 2 * scale, both left to
 * right from 0 over the triangles of area at least 1e-8. */
FM4NEWER_API int fm4newer_weave_sums(const double* area, const double* scale, int64_t n, double* out) {
  int64_t k;
  double a3 = 0.0, s = 0.0;
  if (n < 0 || (n > 0 && (!area || !scale)) || !out) return 1;
  for (k = 0; k < n; ++k) {
    if (area[k] < 1e-8) continue;
    a3 += area[k];
    s += area[k] * 2 * scale[k];
  }
  out[0] = a3;
  out[1] = s;
  return 0;
}

/* Source.metal_badges' picture (_metal_badge_py): out = px (tw x th RGBA) with each texel's red / green / blue
 * round(rgb[k] * g + lut[k * 256 + px] * (1 - g)), g the rmao's green (rw x rh, nearest by integer scaling) / 255.0;
 * alpha copied. Declines (1, nothing promised) a value outside 0..255, where the Python's bytearray raises. */
FM4NEWER_API int fm4newer_metal_badge(const uint8_t* px, size_t px_len, int tw, int th, const uint8_t* rpx,
                                      size_t rpx_len, int rw, int rh, const int* lut, const double* rgb, uint8_t* out) {
  int64_t x, y;
  int k;
  if (tw <= 0 || th <= 0 || rw <= 0 || rh <= 0 || !px || !rpx || !lut || !rgb || !out ||
      px_len < (size_t)tw * (size_t)th * 4 || rpx_len < (size_t)rw * (size_t)rh * 4)
    return 1;
  for (k = 0; k < 768; ++k)
    if (lut[k] < 0 || lut[k] > 255) return 1;
  memcpy(out, px, (size_t)tw * (size_t)th * 4);
  for (y = 0; y < th; ++y) {
    const int64_t ry = y * rh / th;
    for (x = 0; x < tw; ++x) {
      const size_t o = ((size_t)y * (size_t)tw + (size_t)x) * 4;
      const double g = rpx[((size_t)ry * (size_t)rw + (size_t)(x * rw / tw)) * 4 + 1] / 255.0;
      for (k = 0; k < 3; ++k) {
        const double v = py_round(rgb[k] * g + (double)lut[k * 256 + px[o + k]] * (1 - g));
        if (v < 0.0 || v > 255.0) return 1;
        out[o + k] = (uint8_t)v;
      }
    }
  }
  return 0;
}

/* Source.load's FM2023 vertex normals for one mesh (_mesh_normals_py over modelbin's triangle_normals / triangles): per
 * triangle of the index range ib[start .. start + count) (ib: the IndB chunk, 16-byte head, ib_stride 2 / 4 bytes), each
 * corner's normal x = the position buffer's w (pb: VerB -1, 8 bytes a vertex) and y, z = the attribute buffer's NORMAL
 * (ab: ab_stride bytes a vertex, R16G16_SNORM at nrm_off) at index + base, each / 32767.0 floored at -1; turned by the
 * bone's 3 x 3 (xf[6..17]: the world matrix's four rows of x, y, z) when has_bone; its squared length must lie in 0.25..2.25
 * (else the mesh is declined: the Python finds no normals either); normalised.  The face normal from the positions as
 * triangles() makes them (xf[0..2] scale, xf[3..5] offset, then the bone): a triangle whose corners' normals point against
 * it (their dots summed < 0) has all three negated (an inverted mesh's winding, the 458's seat belt).  out: 9 doubles a
 * triangle in FM4's order (corners 0, 2, 1; z negated); flipped[0]: the triangles negated.  1 = declined (an index or a
 * buffer out of range; the Python returns None there). */
FM4NEWER_API int fm4newer_mesh_normals(const uint8_t* ib, size_t ib_len, int ib_stride, int64_t start, int64_t count,
                                       const uint8_t* pb, size_t pb_len, int64_t pb_count, const uint8_t* ab, size_t ab_len,
                                       int ab_stride, int64_t ab_count, int64_t base, int nrm_off, const double* xf,
                                       int has_bone, double* out, int64_t* flipped) {
  int64_t t, ntri, nflip = 0;
  if (!ib || !pb || !ab || !xf || !flipped || (ib_stride != 2 && ib_stride != 4) || start < 0 || count < 0 ||
      pb_count < 0 || ab_count < 0 || ab_stride <= 0 || nrm_off < 0 || nrm_off + 4 > ab_stride ||
      pb_len < 16 + (size_t)pb_count * 8 || ab_len < 16 + (size_t)ab_count * (size_t)ab_stride)
    return 1;
  ntri = count / 3;
  if (ntri > 0 && (!out || ib_len < 16 + (size_t)(start + 3 * ntri) * (size_t)ib_stride)) return 1;
  for (t = 0; t < ntri; ++t) {
    double p[3][3], n[3][3], c[3], a[3], b[3], d = 0.0;
    int k, j;
    for (k = 0; k < 3; ++k) {
      const uint8_t* q = ib + 16 + (size_t)(start + 3 * t + k) * (size_t)ib_stride;
      const int64_t i = ib_stride == 4 ? (int64_t)le32(q) : (int64_t)le16(q);
      const int64_t ai = i + base;
      const uint8_t* pp;
      const uint8_t* aa;
      double v[3], l2;
      if (i < 0 || i >= pb_count || ai < 0 || ai >= ab_count) return 1;
      pp = pb + 16 + (size_t)i * 8;
      aa = ab + 16 + (size_t)ai * (size_t)ab_stride + nrm_off;
      for (j = 0; j < 3; ++j) v[j] = (double)(int16_t)le16(pp + 2 * j) / 32767.0 * xf[j] + xf[3 + j];
      if (has_bone)
        for (j = 0; j < 3; ++j) p[k][j] = v[0] * xf[6 + j] + v[1] * xf[9 + j] + v[2] * xf[12 + j] + xf[15 + j];
      else
        for (j = 0; j < 3; ++j) p[k][j] = v[j];
      v[0] = py_max((double)(int16_t)le16(pp + 6) / 32767.0, -1.0);
      v[1] = py_max((double)(int16_t)le16(aa) / 32767.0, -1.0);
      v[2] = py_max((double)(int16_t)le16(aa + 2) / 32767.0, -1.0);
      if (has_bone)
        for (j = 0; j < 3; ++j) n[k][j] = v[0] * xf[6 + j] + v[1] * xf[9 + j] + v[2] * xf[12 + j];
      else
        for (j = 0; j < 3; ++j) n[k][j] = v[j];
      l2 = n[k][0] * n[k][0] + n[k][1] * n[k][1] + n[k][2] * n[k][2];
      if (!(l2 >= 0.25 && l2 <= 2.25)) return 1;
    }
    for (j = 0; j < 3; ++j) {
      a[j] = p[1][j] - p[0][j];
      b[j] = p[2][j] - p[0][j];
    }
    c[0] = a[1] * b[2] - a[2] * b[1];
    c[1] = a[2] * b[0] - a[0] * b[2];
    c[2] = a[0] * b[1] - a[1] * b[0];
    for (k = 0; k < 3; ++k) d = d + (c[0] * n[k][0] + c[1] * n[k][1] + c[2] * n[k][2]);
    for (k = 0; k < 3; ++k) {
      const double l = sqrt(n[k][0] * n[k][0] + n[k][1] * n[k][1] + n[k][2] * n[k][2]);
      double* o = out + 9 * t + 3 * (k == 0 ? 0 : 3 - k);  /* corners 0, 2, 1 */
      o[0] = n[k][0] / l;
      o[1] = n[k][1] / l;
      o[2] = -(n[k][2] / l);
      if (d < 0.0) {
        o[0] = -o[0];
        o[1] = -o[1];
        o[2] = -o[2];
      }
    }
    if (d < 0.0) ++nflip;
  }
  flipped[0] = nflip;
  return 0;
}
