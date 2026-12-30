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
 *   - fm4newer_mesh_normals: Source.load's FM2023 vertex normals of a mesh in FM4's axes (SOURCE_FIRST);
 *   - fm4newer_backfire_records: _backfire_records_py (the LOD1-5 body model's backfire point records, exhaust_points);
 *   - fm4newer_mesh_tris, fm4newer_mesh_uvs, fm4newer_mesh_morphs, fm4newer_sample_ao: Source.load's triangle reading
 *     (modelbin's triangles / triangle_uvs / triangle_morphs, the car's placement, Tri's area and face normal,
 *     sample_ao);
 *   - fm4newer_part_bounds, fm4newer_pack_sub: make_part's bounds and its vertex packing per subsection (the shared
 *     vertices' keys, fm3conv's s16 / enc_uv / frame_quaternion, damage_word);
 *   - fm4newer_emblem, fm4newer_relief, fm4newer_rim_raster / _rim_polar / _rim_image, fm4newer_tga_rle: the wheel's
 *     pictures (emblem_picture, relief_picture, rim_pictures) and the livery masks' TGAs (tga_rle);
 *   - fm4newer_find_free, fm4newer_paint_mask, fm4newer_chart_mask,
 *     fm4newer_damage_mags: Atlas._find, damage_sheet's paint mask and chart_mask,
 *     damage_stats' offsets; fm4newer_round_unique: model3car.underside's plan points;
 *   - fm4newer_scuff_map, _scuff_edges, _scuff_wear, _scuff_count, _scuff_texels: damage_sheet_fm4 (registry "scuffs":
 *     "fm4"), the damaged sheet's scrapes and worn edges drawn in the car's own space;
 *   - fm4newer_surface_heights: the heights of a part's surface under points (_surface_heights_py: a registry add_meshes
 *     "grid" made at conversion time from the source's own faces).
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
#define FM4NEWER_VERSION 8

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

/* ------------------------------------------------------------------------- Source.load's triangle reading*/

/* index j of an IndB chunk (16-byte head) as modelbin reads it; -1 past its end */
static int64_t ib_index(const uint8_t* ib, size_t ib_len, int ib_stride, int64_t j) {
  const size_t o = 16 + (size_t)j * (size_t)ib_stride;
  if (j < 0 || o + (size_t)ib_stride > ib_len) return -1;
  return ib_stride == 4 ? (int64_t)le32(ib + o) : (int64_t)le16(ib + o);
}

/* Source.load's triangles of one mesh (modelbin.Model.triangles, then the car's placement): per triangle of the index
 * range ib[start .. start + count) each corner's position (pb: VerB -1, 16-byte head, 4 x int16 a vertex: x / 32767.0 x
 * scale + offset, then the bone's rows when has_bone; xf as fm4newer_mesh_normals'), moved to (x, y + dy, -z + dz), in
 * Tri's order (corners 0, 2, 1): 9 doubles a triangle in pts.  af: 4 doubles a triangle, Tri's area and face normal;
 * fn_ok[t] 0 where Tri.fn is None (its normal left 0).  1 = declined (an index or a read past a buffer: the Python
 * raises there). */
FM4NEWER_API int fm4newer_mesh_tris(const uint8_t* ib, size_t ib_len, int ib_stride, int64_t start, int64_t count,
                                    const uint8_t* pb, size_t pb_len, const double* xf, int has_bone, double dy,
                                    double dz, double* pts, double* af, uint8_t* fn_ok) {
  int64_t t, ntri;
  if (!ib || !pb || !xf || (ib_stride != 2 && ib_stride != 4) || start < 0 || count < 0) return 1;
  ntri = count / 3;
  if (ntri > 0 && (!pts || !af || !fn_ok)) return 1;
  for (t = 0; t < ntri; ++t) {
    double p[3][3], a[3], b[3], c[3], l;
    int k, j;
    for (k = 0; k < 3; ++k) {
      const int64_t i = ib_index(ib, ib_len, ib_stride, start + 3 * t + k);
      const uint8_t* pp;
      double v[3], w[3];
      if (i < 0 || 16 + (size_t)i * 8 + 8 > pb_len) return 1;
      pp = pb + 16 + (size_t)i * 8;
      for (j = 0; j < 3; ++j) v[j] = (double)(int16_t)le16(pp + 2 * j) / 32767.0 * xf[j] + xf[3 + j];
      if (has_bone)
        for (j = 0; j < 3; ++j) w[j] = v[0] * xf[6 + j] + v[1] * xf[9 + j] + v[2] * xf[12 + j] + xf[15 + j];
      else
        for (j = 0; j < 3; ++j) w[j] = v[j];
      p[k == 0 ? 0 : 3 - k][0] = w[0];               /* corners 0, 2, 1 */
      p[k == 0 ? 0 : 3 - k][1] = w[1] + dy;
      p[k == 0 ? 0 : 3 - k][2] = -w[2] + dz;
    }
    for (j = 0; j < 3; ++j) {
      a[j] = p[1][j] - p[0][j];
      b[j] = p[2][j] - p[0][j];
    }
    c[0] = a[1] * b[2] - a[2] * b[1];
    c[1] = a[2] * b[0] - a[0] * b[2];
    c[2] = a[0] * b[1] - a[1] * b[0];
    l = sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    for (k = 0; k < 3; ++k)
      for (j = 0; j < 3; ++j) pts[9 * t + 3 * k + j] = p[k][j];
    af[4 * t] = l / 2.0;
    fn_ok[t] = l > 1e-20;
    for (j = 0; j < 3; ++j) af[4 * t + 1 + j] = l > 1e-20 ? c[j] / l : 0.0;
  }
  return 0;
}

/* modelbin.Model.triangle_uvs of one TEXCOORD set: per triangle each corner's (uo + u / 65535.0 x us, vo + v / 65535.0 x
 * vs) (ab: the attribute VerB, 16-byte head, ab_stride bytes a vertex, R16G16_UNORM at off, at index + base; uvxf: uo,
 * us, vo, vs), in Tri's order (corners 0, 2, 1): 6 doubles a triangle.  1 = declined (a read outside the buffers). */
FM4NEWER_API int fm4newer_mesh_uvs(const uint8_t* ib, size_t ib_len, int ib_stride, int64_t start, int64_t count,
                                   int64_t base, const uint8_t* ab, size_t ab_len, int ab_stride, int off,
                                   const double* uvxf, double* out) {
  int64_t t, ntri;
  if (!ib || !ab || !uvxf || (ib_stride != 2 && ib_stride != 4) || start < 0 || count < 0 || ab_stride <= 0 || off < 0)
    return 1;
  ntri = count / 3;
  if (ntri > 0 && !out) return 1;
  for (t = 0; t < ntri; ++t) {
    int k;
    for (k = 0; k < 3; ++k) {
      const int64_t i = ib_index(ib, ib_len, ib_stride, start + 3 * t + k);
      const int64_t a = i + base;
      const uint8_t* q;
      double* o = out + 6 * t + 2 * (k == 0 ? 0 : 3 - k);
      if (i < 0 || a < 0 || 16 + (size_t)a * (size_t)ab_stride + (size_t)off + 4 > ab_len) return 1;
      q = ab + 16 + (size_t)a * (size_t)ab_stride + (size_t)off;
      o[0] = uvxf[0] + (double)le16(q) / 65535.0 * uvxf[1];
      o[1] = uvxf[2] + (double)le16(q + 2) / 65535.0 * uvxf[3];
    }
  }
  return 0;
}

/* sample_ao over n (u, v) pairs (an AO map w x h, gray bytes g): bilinear, clamped at the edges, lifted by ao_min; paint:
 * 1 - (1 - a) x paint_ao on top.  1 = declined (a non-finite coordinate, a map smaller than w x h). */
FM4NEWER_API int fm4newer_sample_ao(const double* uv, int64_t n, int w, int h, const uint8_t* g, size_t g_len,
                                    int paint, double ao_min, double paint_ao, double* out) {
  int64_t k;
  if (n < 0 || w < 1 || h < 1 || !g || g_len < (size_t)w * (size_t)h || (n > 0 && (!uv || !out))) return 1;
  for (k = 0; k < n; ++k) {
    const double x = py_min(py_max(uv[2 * k] * (double)w - 0.5, 0.0), (double)w - 1.0);
    const double y = py_min(py_max(uv[2 * k + 1] * (double)h - 0.5, 0.0), (double)h - 1.0);
    int x0, y0, x1, y1;
    double fx, fy, top, bot, v;
    if (!isfinite(x) || !isfinite(y)) return 1;
    x0 = (int)x;
    y0 = (int)y;
    x1 = x0 + 1 < w - 1 ? x0 + 1 : w - 1;
    y1 = y0 + 1 < h - 1 ? y0 + 1 : h - 1;
    fx = x - (double)x0;
    fy = y - (double)y0;
    top = (double)g[(size_t)y0 * (size_t)w + (size_t)x0] * (1.0 - fx) + (double)g[(size_t)y0 * (size_t)w + (size_t)x1] * fx;
    bot = (double)g[(size_t)y1 * (size_t)w + (size_t)x0] * (1.0 - fx) + (double)g[(size_t)y1 * (size_t)w + (size_t)x1] * fx;
    v = ao_min + (1.0 - ao_min) * (top * (1.0 - fy) + bot * fy) / 255.0;
    out[k] = paint ? 1.0 - (1.0 - v) * paint_ao : v;
  }
  return 0;
}

/* an IEEE half (struct "e") as the double Python unpacks */
static double half_value(unsigned hv) {
  const int e = (int)(hv >> 10) & 31, m = (int)(hv & 1023);
  double v;
  if (e == 0)
    v = ldexp((double)m, -24);
  else if (e == 31)
    v = m ? NAN : INFINITY;
  else
    v = ldexp((double)(m + 1024), e - 25);
  return (hv & 0x8000) ? -v : v;
}

/* modelbin.Model.triangle_morphs as Source.load keeps them: per triangle each corner's damage-morph offset (mb: the MBuf,
 * 16-byte head, mb_stride bytes a vertex, 3 halves; zero for index + base outside 0 .. mb_count) turned by the bone's 3 x 3
 * (w9: rows x, y, z) when has_bone, in Tri.dmg's form: corners 0, 2, 1, z negated, 9 doubles a triangle; nz[t] 1 when a
 * value of the triangle is non-zero (Source.load keeps t.dmg only then).  1 = declined (a read outside the buffers, a
 * non-finite value: the Python raises there or later). */
FM4NEWER_API int fm4newer_mesh_morphs(const uint8_t* ib, size_t ib_len, int ib_stride, int64_t start, int64_t count,
                                      int64_t base, const uint8_t* mb, size_t mb_len, int mb_stride, int64_t mb_count,
                                      const double* w9, int has_bone, double* out, uint8_t* nz) {
  int64_t t, ntri;
  if (!ib || !mb || !w9 || (ib_stride != 2 && ib_stride != 4) || start < 0 || count < 0 || mb_stride < 6 ||
      mb_count < 0)
    return 1;
  ntri = count / 3;
  if (ntri > 0 && (!out || !nz)) return 1;
  for (t = 0; t < ntri; ++t) {
    int k, j, any = 0;
    for (k = 0; k < 3; ++k) {
      const int64_t i = ib_index(ib, ib_len, ib_stride, start + 3 * t + k);
      const int64_t a = i + base;
      double d[3] = {0.0, 0.0, 0.0}, e[3];
      double* o = out + 9 * t + 3 * (k == 0 ? 0 : 3 - k);
      if (i < 0) return 1;
      if (a >= 0 && a < mb_count) {
        const uint8_t* q;
        if (16 + (size_t)a * (size_t)mb_stride + 6 > mb_len) return 1;
        q = mb + 16 + (size_t)a * (size_t)mb_stride;
        for (j = 0; j < 3; ++j) {
          d[j] = half_value(le16(q + 2 * j));
          if (!isfinite(d[j])) return 1;
        }
      }
      if (has_bone)
        for (j = 0; j < 3; ++j) e[j] = d[0] * w9[j] + d[1] * w9[3 + j] + d[2] * w9[6 + j];
      else
        for (j = 0; j < 3; ++j) e[j] = d[j];
      for (j = 0; j < 3; ++j) {
        if (!isfinite(e[j])) return 1;
        if (e[j] != 0.0) any = 1;
      }
      o[0] = e[0];
      o[1] = e[1];
      o[2] = -e[2];
    }
    nz[t] = (uint8_t)any;
  }
  return 0;
}

/* --------------------------------------------------------------------------- make_part's vertex packing*/

/* Python's round(x, nd) of a float, as the integer x 10^nd rounded half to even on the exact value (CPython rounds the
 * exact binary value through its decimal conversion; round(x, nd) is the double nearest bin / 10^nd, so two values round
 * equal exactly when their bins are equal).  s = 10^nd (a few significant bits); |x s| below 2^50.  x s is split exactly
 * as p + err (Veltkamp's split of x, Dekker's product); the bin is p's nearest integer k, moved by one where p + err lies
 * past k +- 0.5 (an exact tie: the even one). */
static int64_t round_bin(double x, double s) {
  const double cx = 134217729.0 * x, xh = cx - (cx - x), xl = x - xh;
  const double p = x * s, err = (xh * s - p) + xl * s;
  const double k = py_round(p), r = p - k;
  if (r >= 0.25) {
    const double d = r - 0.5;
    if (d > -err || (d == -err && fmod(k, 2.0) != 0.0)) return (int64_t)k + 1;
  } else if (r <= -0.25) {
    const double d = r + 0.5;
    if (d < -err || (d == -err && fmod(k, 2.0) != 0.0)) return (int64_t)k - 1;
  }
  return (int64_t)k;
}

/* fm3conv.s16 / u16: round(v x 32767.0) clamped to +-32767, round(v x 65535.0) clamped to 0..65535; 1 = not finite
 * (Python's round raises) */
static int py_s16(double v, int* out) {
  double r = v * 32767.0;
  if (!isfinite(r)) return 1;
  r = py_round(r);
  *out = r > 32767.0 ? 32767 : r < -32767.0 ? -32767 : (int)r;
  return 0;
}

static int py_u16(double v, int* out) {
  double r = v * 65535.0;
  if (!isfinite(r)) return 1;
  r = py_round(r);
  *out = r > 65535.0 ? 65535 : r < 0.0 ? 0 : (int)r;
  return 0;
}

/* fm3conv.enc_uv */
static int py_enc_uv(double u, double off, double scale, int* out) {
  if (scale == 0.0) {
    *out = 0;
    return 0;
  }
  return py_u16((u - off) / scale, out);
}

/* fm3conv.f32 (struct ">f": the double rounded to nearest; 1 = overflow, which Python raises) */
static int py_f32(double v, double* out) {
  const float f = (float)v;
  if (isinf(f) && !isinf(v)) return 1;
  *out = (double)f;
  return 0;
}

/* fm3conv.uv_transform over vals[0], vals[stride], ... (n of them): (f32(min), f32(max - min)), min / max keeping the
 * first of equal values as Python's */
static int py_uv_transform(const double* vals, int64_t n, int64_t stride, double* tr) {
  double lo = vals[0], hi = vals[0];
  int64_t k;
  for (k = 1; k < n; ++k) {
    const double v = vals[k * stride];
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  return py_f32(lo, tr) || py_f32(hi - lo, tr + 1);
}

/* fm3conv.frame_quaternion(n, None): n normalised ((0, 1, 0) when about zero), any_perpendicular's tangent, Shepperd's
 * method.  1 = a value Python's sqrt or division would raise on (here not finite). */
static int py_frame_q(const double* nin, double* q) {
  static const double axes[2][3] = {{1.0, 0.0, 0.0}, {0.0, 0.0, 1.0}};
  double n[3], t[3], b[3], v[3], l, d, tr, s;
  double m00, m10, m20, m01, m11, m21, m02, m12, m22;
  int k, found = 0;
  l = sqrt(nin[0] * nin[0] + nin[1] * nin[1] + nin[2] * nin[2]);
  if (l > 1e-20) {
    n[0] = nin[0] / l;
    n[1] = nin[1] / l;
    n[2] = nin[2] / l;
  } else {
    n[0] = 0.0;
    n[1] = 1.0;
    n[2] = 0.0;
  }
  for (k = 0; k < 2 && !found; ++k) {
    const double* a = axes[k];
    double lv;
    d = a[0] * n[0] + a[1] * n[1] + a[2] * n[2];
    v[0] = a[0] - d * n[0];
    v[1] = a[1] - d * n[1];
    v[2] = a[2] - d * n[2];
    lv = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (lv > 1e-20 && fabs(d) < 0.95) {
      t[0] = v[0] / lv;
      t[1] = v[1] / lv;
      t[2] = v[2] / lv;
      found = 1;
    }
  }
  if (!found) {
    double lc;
    const double c0 = 1.0 * n[2] - 0.0 * n[1], c1 = 0.0 * n[0] - 0.0 * n[2], c2 = 0.0 * n[1] - 1.0 * n[0];
    lc = sqrt(c0 * c0 + c1 * c1 + c2 * c2);
    if (lc > 1e-20) {
      t[0] = c0 / lc;
      t[1] = c1 / lc;
      t[2] = c2 / lc;
    } else {
      t[0] = 1.0;
      t[1] = 0.0;
      t[2] = 0.0;
    }
  }
  b[0] = t[1] * n[2] - t[2] * n[1];
  b[1] = t[2] * n[0] - t[0] * n[2];
  b[2] = t[0] * n[1] - t[1] * n[0];
  m00 = n[0], m10 = n[1], m20 = n[2];
  m01 = b[0], m11 = b[1], m21 = b[2];
  m02 = t[0], m12 = t[1], m22 = t[2];
  tr = m00 + m11 + m22;
  if (tr > 0) {
    s = sqrt(tr + 1.0) * 2;
    q[0] = (m21 - m12) / s, q[1] = (m02 - m20) / s, q[2] = (m10 - m01) / s, q[3] = 0.25 * s;
  } else if (m00 > m11 && m00 > m22) {
    s = sqrt(1.0 + m00 - m11 - m22) * 2;
    q[0] = 0.25 * s, q[1] = (m01 + m10) / s, q[2] = (m02 + m20) / s, q[3] = (m21 - m12) / s;
  } else if (m11 > m22) {
    s = sqrt(1.0 + m11 - m00 - m22) * 2;
    q[0] = (m01 + m10) / s, q[1] = 0.25 * s, q[2] = (m12 + m21) / s, q[3] = (m02 - m20) / s;
  } else {
    s = sqrt(1.0 + m22 - m00 - m11) * 2;
    q[0] = (m02 + m20) / s, q[1] = (m12 + m21) / s, q[2] = 0.25 * s, q[3] = (m10 - m01) / s;
  }
  for (k = 0; k < 4; ++k)
    if (!isfinite(q[k])) return 1;
  return 0;
}

#define NO_DAMAGE_WORD 0x000003FFu

/* fm23car.damage_word as the 32-bit word (big-endian in the pool) of a full-damage offset d; 1 = not finite */
static int py_damage_word(const double* d, double scale, double dmax, uint32_t* out) {
  double x = d[0] * scale, y = d[1] * scale, z = d[2] * scale, m, r;
  int64_t f0, f1, f2;
  m = sqrt(x * x + y * y + z * z);
  r = py_min(m, dmax) / 2 * 1023;
  if (!isfinite(r)) return 1;
  f1 = (int64_t)py_round(r);
  if (f1 == 0) {
    *out = NO_DAMAGE_WORD;
    return 0;
  }
  x = x / m, y = y / m, z = z / m;
  if (y < 0) x = -x, z = -z, f1 = -f1;
  if (!isfinite(x * 1023) || !isfinite(z * 511)) return 1;
  f0 = (int64_t)py_round(x * 1023);
  f2 = (int64_t)py_round(z * 511);
  f0 = f0 > 1023 ? 1023 : f0 < -1023 ? -1023 : f0;
  f2 = f2 > 511 ? 511 : f2 < -511 ? -511 : f2;
  *out = (uint32_t)(f0 & 0x7FF) | ((uint32_t)(f1 & 0x7FF) << 11) | ((uint32_t)(f2 & 0x3FF) << 22);
  return 0;
}

/* CPython's sum() over floats (3.12 on: Neumaier's compensated sum; the int start 0 first: 0.0 + the first value) */
typedef struct {
  double f, c;
  int64_t n;
} PySum;

static void py_sum_add(PySum* s, double x) {
  if (s->n++ == 0) {
    s->f = 0.0 + x;
    s->c = 0.0;
    return;
  }
  {
    const double t = s->f + x;
    if (fabs(s->f) >= fabs(x))
      s->c += (s->f - t) + x;
    else
      s->c += (x - t) + s->f;
    s->f = t;
  }
}

static double py_sum_value(const PySum* s) {
  if (s->n == 0) return 0.0;
  return (s->c != 0.0 && isfinite(s->c)) ? s->f + s->c : s->f;
}

/* make_part's bounds over its corners, subsection after subsection: st holds lo[3], hi[3], then per axis the running sum
 * (f, c) and the count (st[6 + 3 k], st[7 + 3 k], st[8 + 3 k]; zeros before the first call); pos: n points x 3 doubles.
 * min / max keep the first of equal values, the sums are sum()'s.  Afterwards st[6 + 3 k] is sum(axis k) (the
 * compensation folded in) once fm4newer_part_bounds_end has run. */
FM4NEWER_API int fm4newer_part_bounds(const double* pos, int64_t n, double* st) {
  int64_t i;
  int k;
  if (n < 0 || !st || (n > 0 && !pos)) return 1;
  for (k = 0; k < 3; ++k) {
    PySum s;
    s.f = st[6 + 3 * k], s.c = st[7 + 3 * k], s.n = (int64_t)st[8 + 3 * k];
    for (i = 0; i < n; ++i) {
      const double v = pos[3 * i + k];
      if (s.n == 0) {
        st[k] = v, st[3 + k] = v;
      } else {
        if (v < st[k]) st[k] = v;
        if (v > st[3 + k]) st[3 + k] = v;
      }
      py_sum_add(&s, v);
    }
    st[6 + 3 * k] = s.f, st[7 + 3 * k] = s.c, st[8 + 3 * k] = (double)s.n;
  }
  return 0;
}

FM4NEWER_API int fm4newer_part_bounds_end(double* st) {
  int k;
  if (!st) return 1;
  for (k = 0; k < 3; ++k) {
    PySum s;
    s.f = st[6 + 3 * k], s.c = st[7 + 3 * k], s.n = (int64_t)st[8 + 3 * k];
    st[6 + 3 * k] = py_sum_value(&s);
  }
  return 0;
}

typedef struct {
  int64_t p[3], n[3], ao;
  double uv0[2], uv1[2];
  uint32_t word;
} VertKey;

static uint64_t mix64(uint64_t h, uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}

static uint64_t dbits(double v) {
  uint64_t u;
  if (v == 0.0) v = 0.0; /* -0.0 keys as 0.0 (Python's == ) */
  memcpy(&u, &v, 8);
  return u;
}

static uint64_t key_hash(const VertKey* k) {
  uint64_t h = 0x84222325CBF29CE4ull;
  int j;
  for (j = 0; j < 3; ++j) h = mix64(h, (uint64_t)k->p[j]);
  for (j = 0; j < 3; ++j) h = mix64(h, (uint64_t)k->n[j]);
  h = mix64(h, (uint64_t)k->ao);
  h = mix64(h, dbits(k->uv0[0]));
  h = mix64(h, dbits(k->uv0[1]));
  h = mix64(h, dbits(k->uv1[0]));
  h = mix64(h, dbits(k->uv1[1]));
  h = mix64(h, k->word);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  return h;
}

static int key_eq(const VertKey* a, const VertKey* b) {
  return a->p[0] == b->p[0] && a->p[1] == b->p[1] && a->p[2] == b->p[2] && a->n[0] == b->n[0] && a->n[1] == b->n[1] &&
         a->n[2] == b->n[2] && a->ao == b->ao && a->uv0[0] == b->uv0[0] && a->uv0[1] == b->uv0[1] &&
         a->uv1[0] == b->uv1[0] && a->uv1[1] == b->uv1[1] && a->word == b->word;
}

static void put_be32(uint8_t* p, uint32_t v);

static void put_be16(uint8_t* p, int v) {
  p[0] = (uint8_t)((unsigned)v >> 8);
  p[1] = (uint8_t)v;
}

/* make_part's loop over one subsection's triangles (ntri of them): FM4's vertices shared within the subsection (the key
 * of position to 1e-4, normal to 1e-3, AO to 1e-2, the UV0 / own UV1 pair, the damage word: the first corner of a key
 * makes the vertex), each triangle its three indices and a restart.
 *   pos, nrm: 9 doubles a triangle (Tri.p, Tri.n); ao: 3 (Tri.ao, 1.0 without); dmg_on (or NULL: the part has no damage
 *   pools) 1 a triangle with Tri.dmg, dmg its 9 doubles; uv0 (or NULL: not tiled, the swatch's cell) 6 doubles (Tri.uv);
 *   uv1_on 1 a triangle with its own Tri.uv1, uv1 its 6 doubles (else UV1_SCALE's projection of its position).
 *   prm: off[3], hm, uv1_scale, damage_scale, damage_max, sh_c00, sh_l1, restart, first vertex number.
 *   tr: 8 doubles, the subsection's UV transform; tr[0..3] given when not tiled, the rest written.
 *   verts / words: 32 / 4 bytes a new vertex (room for 3 ntri); idx: 4 ntri - 1 indices; nnew[0]: the new vertices.
 * 1 = declined (a value Python's round would raise on, out of memory, an empty subsection). */
FM4NEWER_API int fm4newer_pack_sub(int64_t ntri, const double* pos, const double* nrm, const double* ao,
                                   const uint8_t* dmg_on, const double* dmg, const double* uv0, const uint8_t* uv1_on,
                                   const double* uv1, const double* prm, double* tr, uint8_t* verts, uint8_t* words,
                                   int64_t* idx, int64_t* nnew) {
  const int64_t nc = 3 * ntri;
  const double uvs = prm ? prm[4] : 0.0;
  int64_t cap = 16, c, nv = 0, ni = 0, t;
  int64_t* table = NULL;
  VertKey* keys = NULL;
  double* uv1s = NULL;
  int own_uv1 = 0, rc = 1;
  if (ntri <= 0 || !pos || !nrm || !ao || !uv1_on || !uv1 || !prm || !tr || !verts || !words || !idx || !nnew ||
      (dmg_on && !dmg))
    return 1;
  for (c = 0; c < 9 * ntri; ++c)
    if (!isfinite(pos[c]) || !isfinite(nrm[c]) || (dmg_on && !isfinite(dmg[c]))) return 1;
  for (c = 0; c < nc; ++c)
    if (!isfinite(ao[c])) return 1;
  for (c = 0; c < 6 * ntri; ++c)
    if ((uv0 && !isfinite(uv0[c])) || !isfinite(uv1[c])) return 1;
  for (t = 0; t < ntri; ++t) own_uv1 |= uv1_on[t] != 0;
  while (cap < 2 * nc) cap <<= 1;
  table = (int64_t*)malloc((size_t)cap * sizeof(int64_t));
  keys = (VertKey*)malloc((size_t)nc * sizeof(VertKey));
  uv1s = (double*)malloc((size_t)nc * 2 * sizeof(double));
  if (!table || !keys || !uv1s) goto done;
  for (c = 0; c < cap; ++c) table[c] = -1;
  /* uv1s: own UV1, else (UV1_SCALE x, UV1_SCALE z + 1.0) */
  for (c = 0; c < nc; ++c) {
    if (uv1_on[c / 3]) {
      uv1s[2 * c] = uv1[2 * c];
      uv1s[2 * c + 1] = uv1[2 * c + 1];
    } else {
      uv1s[2 * c] = uvs * pos[3 * c];
      uv1s[2 * c + 1] = uvs * pos[3 * c + 2] + 1.0;
    }
  }
  if (uv0 && (py_uv_transform(uv0, nc, 2, tr) || py_uv_transform(uv0 + 1, nc, 2, tr + 2))) goto done;
  if (py_uv_transform(uv1s, nc, 2, tr + 4) || py_uv_transform(uv1s + 1, nc, 2, tr + 6)) goto done;
  for (c = 0; c < nc; ++c) {
    const double* p = pos + 3 * c;
    const double* n = nrm + 3 * c;
    const double a = ao[c];
    VertKey key;
    int64_t slot, vi = -1;
    int j;
    for (j = 0; j < 3; ++j) {
      const double v = p[j] * 10000;
      if (!(fabs(v) < 4e18)) goto done;
      key.p[j] = (int64_t)py_round(v);
      if (!(fabs(n[j]) < 1e9)) goto done;
      key.n[j] = round_bin(n[j], 1000.0);
    }
    if (!(fabs(a) < 1e9)) goto done;
    key.ao = round_bin(a, 100.0);
    key.uv0[0] = uv0 ? uv0[2 * c] : 0.0;
    key.uv0[1] = uv0 ? uv0[2 * c + 1] : 0.0;
    key.uv1[0] = own_uv1 ? uv1s[2 * c] : 0.0;
    key.uv1[1] = own_uv1 ? uv1s[2 * c + 1] : 0.0;
    key.word = NO_DAMAGE_WORD;
    if (dmg_on && dmg_on[c / 3] && py_damage_word(dmg + 3 * c, prm[5], prm[6], &key.word)) goto done;
    slot = (int64_t)(key_hash(&key) & (uint64_t)(cap - 1));
    while (table[slot] >= 0) {
      if (key_eq(&keys[table[slot]], &key)) {
        vi = table[slot];
        break;
      }
      slot = (slot + 1) & (cap - 1);
    }
    if (vi < 0) {
      int e[16];
      double q[4];
      const double lx = p[0] - prm[0], ly = p[1] - prm[1], lz = p[2] - prm[2];
      const double ln = sqrt(lx * lx + ly * ly + lz * lz);
      uint8_t* o = verts + 32 * nv;
      if (ln > 0) {
        if (py_s16(lx / ln, e) || py_s16(ly / ln, e + 1) || py_s16(lz / ln, e + 2) ||
            py_s16(py_min(1.0, ln / prm[3]), e + 3))
          goto done;
      } else {
        e[0] = e[1] = e[2] = e[3] = 0;
      }
      if (uv0) {
        if (py_enc_uv(uv0[2 * c], tr[0], tr[1], e + 4) || py_enc_uv(uv0[2 * c + 1], tr[2], tr[3], e + 5)) goto done;
      } else {
        e[4] = e[5] = 0;
      }
      if (py_enc_uv(uv1s[2 * c], tr[4], tr[5], e + 6) || py_enc_uv(uv1s[2 * c + 1], tr[6], tr[7], e + 7)) goto done;
      if (py_frame_q(n, q)) goto done;
      for (j = 0; j < 4; ++j)
        if (py_s16(q[j], e + 8 + j)) goto done;
      if (py_s16(prm[7] * a, e + 12) || py_s16(-prm[8] * a * n[1], e + 13) || py_s16(prm[8] * a * n[2], e + 14) ||
          py_s16(-prm[8] * a * n[0], e + 15))
        goto done;
      for (j = 0; j < 16; ++j) put_be16(o + 2 * j, e[j]);
      put_be32(words + 4 * nv, key.word);
      keys[nv] = key;
      table[slot] = nv;
      vi = nv++;
    }
    idx[ni++] = (int64_t)prm[10] + vi;
    if (c % 3 == 2 && c + 1 < nc) idx[ni++] = (int64_t)prm[9];
  }
  nnew[0] = nv;
  rc = 0;
done:
  free(table);
  free(keys);
  free(uv1s);
  return rc;
}

/* ---------------------------------------------------------------------- the wheel's pictures*/

/* emblem_picture's loop: a size x size picture, each texel the mean of the source texels it covers (w x h RGBA px; or,
 * px NULL, every texel flat[0..2] with alpha 255), RGB tint[0..2] in place of the picture's when tint is given, alpha the
 * mask's red (mk: mw x mh RGBA, the texel at (y mh / h, x mw / w)) or else the picture's.  Each channel round(sum / n).
 * 1 = declined (a buffer shorter than its size). */
FM4NEWER_API int fm4newer_emblem(const uint8_t* px, size_t px_len, int w, int h, const int* flat, const int* tint,
                                 const uint8_t* mk, size_t mk_len, int mw, int mh, int size, uint8_t* out) {
  int i, j, k;
  if (w <= 0 || h <= 0 || size <= 0 || !out || (!px && !flat) || (px && px_len < (size_t)w * (size_t)h * 4) ||
      (mk && (mw <= 0 || mh <= 0 || mk_len < ((size_t)(mh - 1) * (size_t)mw + (size_t)mw) * 4)))
    return 1;
  if (mk && ((int64_t)(h - 1) * mh / h >= mh || (int64_t)(w - 1) * mw / w >= mw)) return 1;
  if (flat)
    for (k = 0; k < 3; ++k)
      if (flat[k] < 0 || flat[k] > 255) return 1;
  if (tint)
    for (k = 0; k < 3; ++k)
      if (tint[k] < 0 || tint[k] > 255) return 1;
  for (j = 0; j < size; ++j) {
    const int64_t y0 = (int64_t)j * h / size, y1e = (int64_t)(j + 1) * h / size;
    const int64_t y1 = y0 + 1 > y1e ? y0 + 1 : y1e;
    for (i = 0; i < size; ++i) {
      const int64_t x0 = (int64_t)i * w / size, x1e = (int64_t)(i + 1) * w / size;
      const int64_t x1 = x0 + 1 > x1e ? x0 + 1 : x1e;
      int64_t acc[4] = {0, 0, 0, 0}, n = 0, y, x;
      uint8_t* o = out + ((size_t)j * (size_t)size + (size_t)i) * 4;
      for (y = y0; y < y1; ++y)
        for (x = x0; x < x1; ++x) {
          const uint8_t* p = px ? px + ((size_t)y * (size_t)w + (size_t)x) * 4 : NULL;
          for (k = 0; k < 3; ++k) acc[k] += tint ? tint[k] : p ? p[k] : flat[k];
          if (mk)
            acc[3] += mk[((size_t)(y * mh / h) * (size_t)mw + (size_t)(x * mw / w)) * 4];
          else
            acc[3] += p ? p[3] : 255;
          ++n;
        }
      for (k = 0; k < 4; ++k) o[k] = (uint8_t)py_round((double)acc[k] / (double)n);
    }
  }
  return 0;
}

/* relief_picture: the normal map's mean slope per texel (npx: nw x nh RGBA, x and y in R and G as v / 127.5 - 1.0), alpha
 * the mean of src's channel ch (sw x sh RGBA; 255 without src), the slope less its box blur (radius blur_r), its length x
 * gain (at most 1) closed over a texel (the 3 x 3 maximum), the color col blended to ink by it, each channel rounded.
 * 1 = declined. */
FM4NEWER_API int fm4newer_relief(const uint8_t* npx, size_t n_len, int nw, int nh, const uint8_t* spx, size_t s_len,
                                 int sw, int sh, int ch, int size, const double* col, const double* ink, double gain,
                                 int blur_r, uint8_t* out) {
  const size_t nn = (size_t)size * (size_t)size;
  double *gx, *gy, *bx, *by, *e;
  int* a;
  int i, j, k, rc = 1;
  if (nw <= 0 || nh <= 0 || size <= 0 || !npx || n_len < (size_t)nw * (size_t)nh * 4 || !col || !ink || !out ||
      (spx && (sw <= 0 || sh <= 0 || ch < 0 || ch > 3 || s_len < (size_t)sw * (size_t)sh * 4)))
    return 1;
  gx = (double*)malloc(nn * sizeof(double));
  gy = (double*)malloc(nn * sizeof(double));
  bx = (double*)malloc(nn * sizeof(double));
  by = (double*)malloc(nn * sizeof(double));
  e = (double*)malloc(nn * sizeof(double));
  a = (int*)malloc(nn * sizeof(int));
  if (!gx || !gy || !bx || !by || !e || !a) goto done;
  for (j = 0; j < size; ++j) {
    const int64_t y0 = (int64_t)j * nh / size, y1e = (int64_t)(j + 1) * nh / size;
    const int64_t y1 = y0 + 1 > y1e ? y0 + 1 : y1e;
    for (i = 0; i < size; ++i) {
      const int64_t x0 = (int64_t)i * nw / size, x1e = (int64_t)(i + 1) * nw / size;
      const int64_t x1 = x0 + 1 > x1e ? x0 + 1 : x1e;
      double sx = 0.0, sy = 0.0;
      int64_t n = 0, y, x;
      for (y = y0; y < y1; ++y)
        for (x = x0; x < x1; ++x) {
          const uint8_t* p = npx + ((size_t)y * (size_t)nw + (size_t)x) * 4;
          sx += p[0] / 127.5 - 1.0;
          sy += p[1] / 127.5 - 1.0;
          ++n;
        }
      gx[(size_t)j * size + i] = sx / (double)n;
      gy[(size_t)j * size + i] = sy / (double)n;
      a[(size_t)j * size + i] = 255;
      if (spx) {
        const int64_t ya = (int64_t)j * sh / size, yb0 = (int64_t)(j + 1) * sh / size;
        const int64_t yb = ya + 1 > yb0 ? ya + 1 : yb0;
        const int64_t xa = (int64_t)i * sw / size, xb0 = (int64_t)(i + 1) * sw / size;
        const int64_t xb = xa + 1 > xb0 ? xa + 1 : xb0;
        int64_t s = 0;
        for (y = ya; y < yb; ++y)
          for (x = xa; x < xb; ++x) s += spx[((size_t)y * (size_t)sw + (size_t)x) * 4 + ch];
        a[(size_t)j * size + i] = (int)py_round((double)s / (double)((yb - ya) * (xb - xa)));
      }
    }
  }
  if (fm4newer_box_blur(gx, size, blur_r, bx) || fm4newer_box_blur(gy, size, blur_r, by)) goto done;
  for (k = 0; k < (int)nn; ++k) e[k] = py_min(1.0, gain * sqrt(py_pow2(gx[k] - bx[k]) + py_pow2(gy[k] - by[k])));
  for (j = 0; j < size; ++j)
    for (i = 0; i < size; ++i) {
      double t = 0.0;
      int yy, xx, first = 1;
      uint8_t* o = out + ((size_t)j * size + i) * 4;
      for (yy = j - 1 > 0 ? j - 1 : 0; yy < (j + 2 < size ? j + 2 : size); ++yy)
        for (xx = i - 1 > 0 ? i - 1 : 0; xx < (i + 2 < size ? i + 2 : size); ++xx) {
          const double v = e[(size_t)yy * size + xx];
          if (first || v > t) t = v;
          first = 0;
        }
      for (k = 0; k < 3; ++k) {
        const double v = py_round(col[k] * (1 - t) + ink[k] * t);
        if (!(v >= 0.0 && v <= 255.0)) goto done;
        o[k] = (uint8_t)v;
      }
      o[3] = (uint8_t)a[(size_t)j * size + i];
    }
  rc = 0;
done:
  free(gx);
  free(gy);
  free(bx);
  free(by);
  free(e);
  free(a);
  return rc;
}

/* rim_pictures' first two steps: the faces (nf; pts 9 doubles each, FM2023's points; face 1 for a BLUR_FACE material;
 * sw its swatch RGB; has_uv / uvs its sheet UVs) drawn into an n x n depth buffer seen along the axle (blur_disc_uv:
 * 0.5 + y k, 0.5 + z k, k = 0.5 disc_uv / radius; the nearest x wins), each texel its color shaded by 0.6 + 0.4 |nx| /
 * |n|; then each of the s x s texels (n = s ss) the coverage of BLUR_FACE surfaces (alpha) and their mean color over the
 * ss x ss (pre, 3 doubles a texel, premultiplied).  1 = declined (a non-finite coordinate, a buffer too short). */
FM4NEWER_API int fm4newer_rim_raster(int nf, const double* pts, const uint8_t* face, const int* sw, const uint8_t* has_uv,
                                     const double* uvs, const uint8_t* sheet, size_t sheet_len, int sheet_size,
                                     double radius, double disc_uv, int s, int ss, double* alpha, double* pre) {
  const int n = s * ss;
  const double kk = 0.5 * disc_uv / radius;
  double* zb;
  int8_t* cf;
  uint8_t* cc;
  int f, i, j, rc = 1;
  if (nf < 0 || s <= 0 || ss <= 0 || !alpha || !pre || (nf > 0 && (!pts || !face || !sw || !has_uv || !uvs)) ||
      (sheet && (sheet_size <= 0 || sheet_len < (size_t)sheet_size * (size_t)sheet_size * 4)))
    return 1;
  zb = (double*)malloc((size_t)n * (size_t)n * sizeof(double));
  cf = (int8_t*)malloc((size_t)n * (size_t)n);
  cc = (uint8_t*)malloc((size_t)n * (size_t)n * 3);
  if (!zb || !cf || !cc) goto done;
  for (i = 0; i < n * n; ++i) zb[i] = INFINITY, cf[i] = -1;
  for (f = 0; f < nf; ++f) {
    const double* p = pts + 9 * f;
    const double* uv = uvs + 6 * f;
    double xs[3], ys[3], a[3], b[3], nx, ny, nz, ln, shade, area, mnx, mxx, mny, mxy, fx0, fx1, fy0, fy1;
    int k, flat[3], x0, x1, y0, y1;
    for (k = 0; k < 3; ++k) {
      xs[k] = (0.5 + p[3 * k + 1] * kk) * n;
      ys[k] = (0.5 + p[3 * k + 2] * kk) * n;
      if (!isfinite(xs[k]) || !isfinite(ys[k])) goto done;
    }
    for (k = 0; k < 3; ++k) {
      a[k] = p[3 + k] - p[k];
      b[k] = p[6 + k] - p[k];
    }
    nx = a[1] * b[2] - a[2] * b[1];
    ny = a[2] * b[0] - a[0] * b[2];
    nz = a[0] * b[1] - a[1] * b[0];
    ln = sqrt(nx * nx + ny * ny + nz * nz);
    if (ln == 0) continue;
    shade = 0.6 + 0.4 * fabs(nx) / ln;
    area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0]);
    if (fabs(area) < 1e-12) continue;
    mnx = py_min(py_min(xs[0], xs[1]), xs[2]);
    mxx = py_max(py_max(xs[0], xs[1]), xs[2]);
    mny = py_min(py_min(ys[0], ys[1]), ys[2]);
    mxy = py_max(py_max(ys[0], ys[1]), ys[2]);
    fx0 = py_max(0.0, floor(mnx)), fx1 = py_min(n - 1.0, ceil(mxx));
    fy0 = py_max(0.0, floor(mny)), fy1 = py_min(n - 1.0, ceil(mxy));
    if (fx0 > fx1 || fy0 > fy1) continue;
    x0 = (int)fx0, x1 = (int)fx1, y0 = (int)fy0, y1 = (int)fy1;
    if (!has_uv[f])
      for (k = 0; k < 3; ++k) {
        const double v = py_round(sw[3 * f + k] * shade);
        flat[k] = v > 255.0 ? 255 : (int)v;
        if (v < 0.0) goto done;
      }
    else if (!sheet)
      goto done;
    for (j = y0; j <= y1; ++j) {
      const double py = j + 0.5;
      for (i = x0; i <= x1; ++i) {
        const double px = i + 0.5;
        const double w0 = ((xs[1] - px) * (ys[2] - py) - (xs[2] - px) * (ys[1] - py)) / area;
        const double w1 = ((xs[2] - px) * (ys[0] - py) - (xs[0] - px) * (ys[2] - py)) / area;
        const double w2 = 1.0 - w0 - w1;
        double d;
        const size_t o = (size_t)j * (size_t)n + (size_t)i;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        d = w0 * p[0] + w1 * p[3] + w2 * p[6];
        if (d >= zb[o]) continue;
        zb[o] = d;
        cf[o] = (int8_t)(face[f] ? 1 : 0);
        if (!has_uv[f]) {
          for (k = 0; k < 3; ++k) cc[o * 3 + k] = (uint8_t)flat[k];
        } else {
          const double u = w0 * uv[0] + w1 * uv[2] + w2 * uv[4];
          const double v = w0 * uv[1] + w1 * uv[3] + w2 * uv[5];
          const double tv = trunc(v * sheet_size), tu = trunc(u * sheet_size);
          size_t t;
          if (!isfinite(tv) || !isfinite(tu)) goto done;
          t = ((size_t)py_min(sheet_size - 1.0, py_max(0.0, tv)) * (size_t)sheet_size +
               (size_t)py_min(sheet_size - 1.0, py_max(0.0, tu))) * 4;
          for (k = 0; k < 3; ++k) {
            const double c = py_round(sheet[t + k] * shade);
            cc[o * 3 + k] = (uint8_t)(c > 255.0 ? 255 : c);
          }
        }
      }
    }
  }
  for (j = 0; j < s; ++j)
    for (i = 0; i < s; ++i) {
      const size_t o = (size_t)j * s + i;
      double acc[3] = {0.0, 0.0, 0.0};
      int k = 0, dj, di;
      for (dj = 0; dj < ss; ++dj) {
        const size_t row = ((size_t)j * ss + dj) * (size_t)n + (size_t)i * ss;
        for (di = 0; di < ss; ++di)
          if (cf[row + di] == 1) {
            ++k;
            acc[0] += cc[(row + di) * 3];
            acc[1] += cc[(row + di) * 3 + 1];
            acc[2] += cc[(row + di) * 3 + 2];
          }
      }
      alpha[o] = (double)k / (double)(ss * ss);
      if (k) {
        acc[0] /= ss * ss;
        acc[1] /= ss * ss;
        acc[2] /= ss * ss;
      }
      pre[3 * o] = acc[0], pre[3 * o + 1] = acc[1], pre[3 * o + 2] = acc[2];
    }
  rc = 0;
done:
  free(zb);
  free(cf);
  free(cc);
  return rc;
}

/* rim_pictures' prefix sums round each circle: ring[r na + k] the texel of polar step k at radius r; cum: per ring
 * (na + 1) x 4 running sums of (alpha, pre[0..2]) from zero */
FM4NEWER_API int fm4newer_rim_polar(const double* alpha, const double* pre, int64_t ntex, const int64_t* ring, int nr,
                                    int na, double* cum) {
  int r, k, c;
  if (nr <= 0 || na <= 0 || !alpha || !pre || !ring || !cum) return 1;
  for (r = 0; r < nr; ++r) {
    double* cr = cum + (size_t)r * (size_t)(na + 1) * 4;
    for (c = 0; c < 4; ++c) cr[c] = 0.0;
    for (k = 0; k < na; ++k) {
      const int64_t o = ring[(size_t)r * na + k];
      double v[4];
      if (o < 0 || o >= ntex) return 1;
      v[0] = alpha[o], v[1] = pre[3 * o], v[2] = pre[3 * o + 1], v[3] = pre[3 * o + 2];
      for (c = 0; c < 4; ++c) cr[4 * (k + 1) + c] = cr[4 * k + c] + v[c];
    }
  }
  return 0;
}

/* one of rim_pictures' pictures (s x s RGBA into out): per texel its ring r = min(nr - 1, round(hyp)) (hyp: the texel
 * center's distance from the disc's center, kidx: its polar step), the sharp coverage and color (half 0) or their mean
 * over the 2 half + 1 polar steps round it, the color un-premultiplied (else the ring's fill, 3 doubles a ring), alpha x g
 * (at most 1; g != 1), lifted, cut past `cut` texels from the center over fade texels (has_cut). */
FM4NEWER_API int fm4newer_rim_image(const double* alpha, const double* pre, const double* cum, int nr, int na, int s,
                                    int half, const double* hyp, const int64_t* kidx, const double* fill, double g,
                                    double lift, int has_cut, double cut, double fade, uint8_t* out) {
  int64_t o;
  const int64_t nt = (int64_t)s * s;
  if (s <= 0 || nr <= 0 || na <= 0 || half < 0 || !alpha || !pre || !cum || !hyp || !kidx || !fill || !out) return 1;
  for (o = 0; o < nt; ++o) {
    double a, cr, cg, cb, rgb[3], rh = py_round(hyp[o]);
    int r, c;
    if (!isfinite(rh)) return 1;
    r = rh < nr - 1 ? (int)rh : nr - 1;
    if (half == 0) {
      a = alpha[o], cr = pre[3 * o], cg = pre[3 * o + 1], cb = pre[3 * o + 2];
    } else {
      const int64_t k = kidx[o], lo = k - half, hi = k + half + 1;
      const double* cm = cum + (size_t)r * (size_t)(na + 1) * 4;
      int64_t seg[2][2];
      int ns, si;
      double tot[4] = {0.0, 0.0, 0.0, 0.0};
      const int m = 2 * half + 1;
      if (k < 0 || k >= na) return 1;
      if (lo >= 0 && hi <= na) {
        seg[0][0] = lo, seg[0][1] = hi, ns = 1;
      } else if (lo < 0) {
        seg[0][0] = ((lo % na) + na) % na, seg[0][1] = na, seg[1][0] = 0, seg[1][1] = hi, ns = 2;
      } else {
        seg[0][0] = lo, seg[0][1] = na, seg[1][0] = 0, seg[1][1] = hi - na, ns = 2;
      }
      for (si = 0; si < ns; ++si) {
        if (seg[si][0] < 0 || seg[si][1] > na || seg[si][0] > na || seg[si][1] < 0) return 1;
        for (c = 0; c < 4; ++c) tot[c] += cm[4 * seg[si][1] + c] - cm[4 * seg[si][0] + c];
      }
      a = tot[0] / m, cr = tot[1] / m, cg = tot[2] / m, cb = tot[3] / m;
    }
    if (a > 1e-6) {
      rgb[0] = cr / a, rgb[1] = cg / a, rgb[2] = cb / a;
    } else {
      rgb[0] = fill[3 * r], rgb[1] = fill[3 * r + 1], rgb[2] = fill[3 * r + 2];
    }
    if (g != 1.0) a = py_min(1.0, a * g);
    a = a + (1.0 - a) * lift;
    if (has_cut) a *= py_min(1.0, py_max(0.0, (cut - hyp[o]) / fade));
    for (c = 0; c < 4; ++c) {
      const double v = py_round(c < 3 ? rgb[c] : a * 255);
      if (!(v >= 0.0)) return 1;
      out[4 * o + c] = (uint8_t)(v > 255.0 ? 255 : v);
    }
  }
  return 0;
}

/* tga_rle's pixel packets (after its 18-byte head): rows bottom up, runs of 2-128 equal values as run packets, the rest
 * as raw packets, each value 4 times (R = G = B = A).  out: room for 5 w h bytes; returns the bytes written (-1 =
 * declined). */
FM4NEWER_API int64_t fm4newer_tga_rle(const uint8_t* grey, size_t len, int w, int h, uint8_t* out) {
  int64_t o = 0;
  int y;
  if (w <= 0 || h <= 0 || !grey || !out || len < (size_t)w * (size_t)h) return -1;
  for (y = h - 1; y >= 0; --y) {
    const uint8_t* row = grey + (size_t)y * (size_t)w;
    int x = 0;
    while (x < w) {
      int n = 1, k;
      while (x + n < w && n < 128 && row[x + n] == row[x]) ++n;
      if (n > 1) {
        out[o++] = (uint8_t)(0x80 | (n - 1));
        for (k = 0; k < 4; ++k) out[o++] = row[x];
        x += n;
        continue;
      }
      n = 1;
      while (x + n < w && n < 128 && (x + n + 1 >= w || row[x + n] != row[x + n + 1])) ++n;
      out[o++] = (uint8_t)(n - 1);
      for (k = 0; k < n; ++k) {
        int c;
        for (c = 0; c < 4; ++c) out[o++] = row[x + k];
      }
      x += n;
    }
  }
  return o;
}

/* ----------------------------------------------------------------- the sheets and the damage*/

/* Atlas._find: the first (row by row, on step) free bw x bh block window of the g x g grid (non-zero = taken); at[0..1]
 * its top-left.  0 = found, 2 = none, 1 = declined. */
FM4NEWER_API int fm4newer_find_free(const uint8_t* grid, size_t len, int g, int bw, int bh, int step, int* at) {
  int64_t* sat;
  int x, y, bx, by, rc = 2;
  if (g <= 0 || step <= 0 || !grid || !at || len < (size_t)g * (size_t)g) return 1;
  sat = (int64_t*)calloc(((size_t)g + 1) * ((size_t)g + 1), sizeof(int64_t));
  if (!sat) return 1;
  for (y = 0; y < g; ++y) {
    int64_t run = 0;
    const size_t o = (size_t)(y + 1) * (g + 1), p = (size_t)y * (g + 1);
    for (x = 0; x < g; ++x) {
      run += grid[(size_t)y * g + x];
      sat[o + x + 1] = sat[p + x + 1] + run;
    }
  }
  for (by = 0; by <= g - bh && rc == 2; by += step)
    for (bx = 0; bx <= g - bw; bx += step) {
      const size_t a = (size_t)by * (g + 1), b = (size_t)(by + bh) * (g + 1);
      if (sat[b + bx + bw] - sat[a + bx + bw] - sat[b + bx] + sat[a + bx] == 0) {
        at[0] = bx, at[1] = by, rc = 0;
        break;
      }
    }
  free(sat);
  return rc;
}

/* damage_sheet's paint mask: 1 where a texel's four bytes are paint[0..3]; the count in count[0] */
FM4NEWER_API int fm4newer_paint_mask(const uint8_t* rgba, int64_t n, const uint8_t* paint, uint8_t* out, int64_t* count) {
  int64_t i, c = 0;
  if (n < 0 || !rgba || !paint || !out || !count) return 1;
  for (i = 0; i < n; ++i) {
    const uint8_t* p = rgba + 4 * i;
    out[i] = (uint8_t)(p[0] == paint[0] && p[1] == paint[1] && p[2] == paint[2] && p[3] == paint[3]);
    c += out[i];
  }
  count[0] = c;
  return 0;
}

/* chart_mask: a q x q coverage of UV triangles (uv: 6 doubles each), each texel center tested and the texels under the
 * corners set, grown by one texel.  out: q x q bytes.  1 = declined (a non-finite coordinate). */
FM4NEWER_API int fm4newer_chart_mask(const double* uv, int64_t ntri, int q, uint8_t* out) {
  uint8_t* m;
  int64_t t;
  int x, y;
  if (q <= 0 || ntri < 0 || !out || (ntri > 0 && !uv)) return 1;
  m = (uint8_t*)calloc((size_t)q * (size_t)q, 1);
  if (!m) return 1;
  for (t = 0; t < ntri; ++t) {
    double px[3], py[3], den, lo, hi;
    int k, x0, x1, y0, y1;
    for (k = 0; k < 3; ++k) {
      double rx, ry;
      px[k] = uv[6 * t + 2 * k] * q - 0.5;
      py[k] = uv[6 * t + 2 * k + 1] * q - 0.5;
      rx = py_round(px[k]), ry = py_round(py[k]);
      if (!isfinite(rx) || !isfinite(ry)) {
        free(m);
        return 1;
      }
      m[(size_t)py_min(q - 1.0, py_max(0.0, ry)) * q + (size_t)py_min(q - 1.0, py_max(0.0, rx))] = 1;
    }
    den = (py[1] - py[2]) * (px[0] - px[2]) + (px[2] - px[1]) * (py[0] - py[2]);
    if (fabs(den) < 1e-12) continue;
    lo = py_max(0.0, floor(py_min(py_min(py[0], py[1]), py[2])));
    hi = py_min(q - 1.0, ceil(py_max(py_max(py[0], py[1]), py[2])));
    if (lo > hi) continue;
    y0 = (int)lo, y1 = (int)hi;
    lo = py_max(0.0, floor(py_min(py_min(px[0], px[1]), px[2])));
    hi = py_min(q - 1.0, ceil(py_max(py_max(px[0], px[1]), px[2])));
    if (lo > hi) continue;
    x0 = (int)lo, x1 = (int)hi;
    for (y = y0; y <= y1; ++y)
      for (x = x0; x <= x1; ++x) {
        const double w0 = ((py[1] - py[2]) * (x - px[2]) + (px[2] - px[1]) * (y - py[2])) / den;
        const double w1 = ((py[2] - py[0]) * (x - px[2]) + (px[0] - px[2]) * (y - py[2])) / den;
        if (w0 >= 0 && w1 >= 0 && w0 + w1 <= 1) m[(size_t)y * q + x] = 1;
      }
  }
  memcpy(out, m, (size_t)q * (size_t)q);
  for (y = 0; y < q; ++y)
    for (x = 0; x < q; ++x)
      if (m[(size_t)y * q + x]) {
        int dy, dx;
        for (dy = -1; dy <= 1; ++dy)
          for (dx = -1; dx <= 1; ++dx)
            if (x + dx >= 0 && x + dx < q && y + dy >= 0 && y + dy < q) out[(size_t)(y + dy) * q + x + dx] = 1;
      }
  free(m);
  return 0;
}

/* damage_stats over one damage pool (n big-endian words): the moving vertices' offsets |d| (decode_damage_word: above
 * 1e-4 m) into mags, their count returned (-1 = declined) */
FM4NEWER_API int64_t fm4newer_damage_mags(const uint8_t* data, size_t len, int64_t n, double* mags) {
  int64_t i, k = 0;
  if (n < 0 || !data || len < (size_t)n * 4 || (n > 0 && !mags)) return -1;
  for (i = 0; i < n; ++i) {
    const uint8_t* p = data + 4 * i;
    const uint32_t w = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    int v0 = (int)(w & 0x7FF), v1 = (int)((w >> 11) & 0x7FF), v2 = (int)((w >> 22) & 0x3FF);
    double f0, f1, f2, y, d0, d1, d2, m;
    if (v0 & 0x400) v0 -= 0x800;
    if (v1 & 0x400) v1 -= 0x800;
    if (v2 & 0x200) v2 -= 0x400;
    f0 = py_max(-1.0, v0 / 1023.0);
    f1 = py_max(-1.0, v1 / 1023.0);
    f2 = py_max(-1.0, v2 / 511.0);
    y = sqrt(fabs(1.0 - f0 * f0 - f2 * f2));
    d0 = 2 * f1 * f0, d1 = 2 * f1 * y, d2 = 2 * f1 * f2;
    m = sqrt(d0 * d0 + d1 * d1 + d2 * d2);
    if (m > 1e-4) mags[k++] = m;
  }
  return k;
}

/* damage_sheet's quarter-resolution fields (qq texels): the chart edges' weight from the blurred chart mask (cm 0: none),
 * the noise as the sum of nl layers (noise: nl x qq doubles) times their weights, and from them the alpha and the gray */
FM4NEWER_API int fm4newer_damage_fields(const double* blur, const uint8_t* cm, const double* noise, const double* wgt,
                                        int nl, int64_t qq, double* edge, double* al, double* grey) {
  int64_t i;
  int l;
  if (qq < 0 || nl < 0 || !blur || !cm || !edge || !al || !grey || (nl > 0 && (!noise || !wgt))) return 1;
  for (i = 0; i < qq; ++i) {
    double nz = 0.0;
    const double e = cm[i] ? py_min(1.0, py_max(0.0, (1.0 - blur[i]) * 2.0)) : 0.0;
    for (l = 0; l < nl; ++l) nz += wgt[l] * noise[(size_t)l * (size_t)qq + (size_t)i];
    edge[i] = e;
    al[i] = py_min(0.95, py_max(0.0, 0.9 * (nz - 0.3) + 0.6 * e));
    grey[i] = py_min(170.0, py_max(60.0, 120.0 + 70.0 * (nz - 0.5) - 25.0 * e));
  }
  return 0;
}

/* ------------------------------------------------------------------------------ damage_sheet_fm4 (registry scuffs) */

/* The scuffs in FM4's style are drawn in the car's own space: every paint texel knows its place and normal on the car
 * (scuff_map), so a scrape runs level along the body whichever way its chart lies on the sheet. Values and order of
 * operations as fm23car's _scuff_*_py. A map texel is six int16: the place in 1 / 4000 m, the normal x 32767; a normal of
 * all zeros = no paint there. Rows y0 .. y1 - 1 only, so the caller runs bands on the cores. */

/* the paint triangles (p, n: 9 doubles each, uv: 6) into the map's rows; the first triangle on a texel stays */
FM4NEWER_API int fm4newer_scuff_map(const double* p, const double* n, const double* uv, int64_t ntri, int s, int y0, int y1,
                                    int16_t* out) {
  int64_t t;
  if (s <= 0 || ntri < 0 || y0 < 0 || y1 > s || y0 > y1 || !out || (ntri > 0 && (!p || !n || !uv))) return 1;
  for (t = 0; t < 18 * ntri; ++t)
    if (!isfinite(t < 9 * ntri ? p[t] : n[t - 9 * ntri])) return 1;
  memset(out, 0, (size_t)(y1 - y0) * (size_t)s * 6 * sizeof(int16_t));
  for (t = 0; t < ntri; ++t) {
    double px[3], py[3], den, lo, hi;
    int k, x, y, x0, x1, r0, r1;
    const double *P = p + 9 * t, *N = n + 9 * t;
    for (k = 0; k < 3; ++k) {
      px[k] = uv[6 * t + 2 * k] * s - 0.5;
      py[k] = uv[6 * t + 2 * k + 1] * s - 0.5;
      if (!isfinite(px[k]) || !isfinite(py[k])) return 1;
    }
    den = (py[1] - py[2]) * (px[0] - px[2]) + (px[2] - px[1]) * (py[0] - py[2]);
    if (fabs(den) < 1e-12) continue;
    lo = py_max((double)y0, floor(py_min(py_min(py[0], py[1]), py[2])));
    hi = py_min(y1 - 1.0, ceil(py_max(py_max(py[0], py[1]), py[2])));
    if (lo > hi) continue;
    r0 = (int)lo, r1 = (int)hi;
    lo = py_max(0.0, floor(py_min(py_min(px[0], px[1]), px[2])));
    hi = py_min(s - 1.0, ceil(py_max(py_max(px[0], px[1]), px[2])));
    if (lo > hi) continue;
    x0 = (int)lo, x1 = (int)hi;
    for (y = r0; y <= r1; ++y)
      for (x = x0; x <= x1; ++x) {
        int16_t* o = out + ((size_t)(y - y0) * s + x) * 6;
        const double w0 = ((py[1] - py[2]) * (x - px[2]) + (px[2] - px[1]) * (y - py[2])) / den;
        const double w1 = ((py[2] - py[0]) * (x - px[2]) + (px[0] - px[2]) * (y - py[2])) / den;
        const double w2 = 1.0 - w0 - w1;
        double m[3], l;
        if (!(w0 >= 0 && w1 >= 0 && w0 + w1 <= 1) || o[3] || o[4] || o[5]) continue;
        for (k = 0; k < 3; ++k) m[k] = w0 * N[k] + w1 * N[3 + k] + w2 * N[6 + k];
        l = sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        if (l < 1e-9) continue;
        for (k = 0; k < 3; ++k) {
          const double v = py_round((w0 * P[k] + w1 * P[3 + k] + w2 * P[6 + k]) * 4000.0);
          o[k] = (int16_t)py_min(32767.0, py_max(-32767.0, v));
          o[3 + k] = (int16_t)py_round(m[k] / l * 32767.0);
        }
      }
  }
  return 0;
}

/* the map grown by `grow` texels over bare texels (filtering, mips; each takes its first covered neighbor's), then the
 * chamfer distance (3 a side step, 4 a diagonal, at most 65535) of every texel from a panel's edge: a texel of the
 * ungrown map beside a bare one, or where the normal turns (dot below bend) or the place jumps (over jump map units)
 * within step texels.  ends: 0 bare, 1 a chart's texel, 2 one of a chart that faces the car's front or rear (its normals
 * lie along the car more than any other way), + 2 for the grown texels */
FM4NEWER_API int fm4newer_scuff_edges(int16_t* map, int s, int grow, int step, double bend, double jump, uint16_t* dist,
                                      uint8_t* ends) {
  static const int kDx[8] = {1, -1, 0, 0, 1, -1, 1, -1}, kDy[8] = {0, 0, 1, -1, 1, 1, -1, -1};
  uint8_t* have;
  int32_t* stack;
  size_t top;
  int x, y, k, g;
  const size_t n = (size_t)(s > 0 ? s : 0) * (size_t)(s > 0 ? s : 0);
  if (s <= 0 || grow < 0 || step < 1 || !map || !dist || !ends) return 1;
  have = (uint8_t*)malloc(n);
  stack = (int32_t*)malloc(n * sizeof(int32_t));
  if (!have || !stack) {
    free(have);
    free(stack);
    return 1;
  }
  for (y = 0; y < s; ++y)
    for (x = 0; x < s; ++x) {
      const int16_t* o = map + ((size_t)y * s + x) * 6;
      have[(size_t)y * s + x] = (uint8_t)(o[3] || o[4] || o[5]);
    }
  for (y = 0; y < s; ++y)
    for (x = 0; x < s; ++x) {
      const size_t i = (size_t)y * s + x;
      const int16_t* o = map + i * 6;
      int edge = 0;
      dist[i] = 65535;
      if (!have[i]) continue;
      for (k = 0; k < 4 && !edge; ++k) {
        const int ax = x + kDx[k], ay = y + kDy[k], bx = x + step * kDx[k], by = y + step * kDy[k];
        if (ax >= 0 && ax < s && ay >= 0 && ay < s && !have[(size_t)ay * s + ax]) edge = 1;
        if (!edge && bx >= 0 && bx < s && by >= 0 && by < s && have[(size_t)by * s + bx]) {
          const int16_t* q = map + ((size_t)by * s + bx) * 6;
          const double dot = ((double)o[3] * q[3] + (double)o[4] * q[4] + (double)o[5] * q[5]) / (32767.0 * 32767.0);
          const double d0 = (double)o[0] - q[0], d1 = (double)o[1] - q[1], d2 = (double)o[2] - q[2];
          if (dot < bend || d0 * d0 + d1 * d1 + d2 * d2 > jump * jump) edge = 1;
        }
      }
      if (edge) dist[i] = 0;
    }
  /* the charts: texels joined by their sides */
  memset(ends, 0, n);
  for (y = 0; y < s; ++y)
    for (x = 0; x < s; ++x) {
      int64_t sum[3] = {0, 0, 0};
      size_t head = 0;
      if (!have[(size_t)y * s + x] || ends[(size_t)y * s + x]) continue;
      top = 0;
      stack[top++] = y * s + x;
      ends[(size_t)y * s + x] = 1;
      while (head < top) {
        const int i = stack[head++], cx = i % s, cy = i / s;
        for (k = 0; k < 3; ++k) sum[k] += abs(map[(size_t)i * 6 + 3 + k]);
        for (k = 0; k < 4; ++k) {
          const int ax = cx + kDx[k], ay = cy + kDy[k];
          const size_t j = (size_t)(ay * (int64_t)s + ax);
          if (ax < 0 || ax >= s || ay < 0 || ay >= s || !have[j] || ends[j]) continue;
          ends[j] = 1;
          stack[top++] = (int32_t)j;
        }
      }
      if (sum[2] > sum[0] && sum[2] > sum[1])
        for (head = 0; head < top; ++head) ends[stack[head]] = 2;
    }
  free(stack);
  for (g = 1; g <= grow; ++g)
    for (y = 0; y < s; ++y)
      for (x = 0; x < s; ++x) {
        const size_t i = (size_t)y * s + x;
        if (have[i]) continue;
        for (k = 0; k < 8; ++k) {
          const int ax = x + kDx[k], ay = y + kDy[k];
          size_t j;
          if (ax < 0 || ax >= s || ay < 0 || ay >= s) continue;
          j = (size_t)ay * s + ax;
          if (have[j] && have[j] <= g) {
            memcpy(map + i * 6, map + j * 6, 6 * sizeof(int16_t));
            ends[i] = (uint8_t)(ends[j] < 3 ? ends[j] + 2 : ends[j]);
            have[i] = (uint8_t)(g + 1);
            break;
          }
        }
      }
  free(have);
  for (y = 0; y < s; ++y)
    for (x = 0; x < s; ++x) {
      const size_t i = (size_t)y * s + x;
      int d = dist[i];
      if (x > 0 && dist[i - 1] + 3 < d) d = dist[i - 1] + 3;
      if (y > 0) {
        if (dist[i - s] + 3 < d) d = dist[i - s] + 3;
        if (x > 0 && dist[i - s - 1] + 4 < d) d = dist[i - s - 1] + 4;
        if (x < s - 1 && dist[i - s + 1] + 4 < d) d = dist[i - s + 1] + 4;
      }
      dist[i] = (uint16_t)d;
    }
  for (y = s - 1; y >= 0; --y)
    for (x = s - 1; x >= 0; --x) {
      const size_t i = (size_t)y * s + x;
      int d = dist[i];
      if (x < s - 1 && dist[i + 1] + 3 < d) d = dist[i + 1] + 3;
      if (y < s - 1) {
        if (dist[i + s] + 3 < d) d = dist[i + s] + 3;
        if (x < s - 1 && dist[i + s + 1] + 4 < d) d = dist[i + s + 1] + 4;
        if (x > 0 && dist[i + s - 1] + 4 < d) d = dist[i + s - 1] + 4;
      }
      dist[i] = (uint16_t)d;
    }
  return 0;
}

/* value noise 0 .. 1 over a hashed grid (smoothstep-bilinear) */
static double scuff_hash(int x, int y, uint32_t seed) {
  uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return h / 4294967296.0;
}
static double scuff_noise(double x, double y, uint32_t seed) {
  const double fx = floor(x), fy = floor(y);
  const int ix = (int)fx, iy = (int)fy;
  double tx = x - fx, ty = y - fy, a, b;
  tx = tx * tx * (3 - 2 * tx);
  ty = ty * ty * (3 - 2 * ty);
  a = scuff_hash(ix, iy, seed);
  a = a + (scuff_hash(ix + 1, iy, seed) - a) * tx;
  b = scuff_hash(ix, iy + 1, seed);
  b = b + (scuff_hash(ix + 1, iy + 1, seed) - b) * tx;
  return a + (b - a) * ty;
}
static double scuff_ramp(double lo, double hi, double v) {
  v = (v - lo) / (hi - lo);
  return v < 0 ? 0.0 : v > 1 ? 1.0 : v;
}

/* One face direction's wear at u along the scrape, v across it (meters), e meters from a panel's edge: out[0] how early it
 * shows (any scale: damage_sheet_fm4 ranks it), out[1] the gray's grain, -1 .. 1.
 *   band   where along and across the panel things scraped by: long, level, clustered
 *   drag   the marks inside a band: thin, long, their ends torn by `tear`
 *   chip   worn edges: patches with hard, ragged outlines, some stretches of an edge left whole */
static void scuff_wear(double u, double v, double e, double low, uint32_t seed, double* out) {
  const double warp = (scuff_noise(u / 0.35, v / 0.30, seed + 1) - 0.5) * 0.040;
  const double w = v + warp;
  /* where things scraped by: patches longer than high, in level clusters */
  const double band = 0.46 * scuff_noise(u / 0.40, w / 0.130, seed + 2) + 0.33 * scuff_noise(u / 0.17, w / 0.050, seed + 3) +
                      0.21 * scuff_noise(u / 0.075, w / 0.020, seed + 13) + 0.14 * low;
  /* the marks inside: thin, long, their ends torn */
  const double tear = scuff_noise(u / 0.020, w / 0.0062, seed + 4);
  const double drag = 0.40 * scuff_noise(u / 0.21, w / 0.0125, seed + 5) + 0.35 * scuff_noise(u / 0.13, w / 0.0066, seed + 6) +
                      0.25 * scuff_noise(u / 0.075, w / 0.0038, seed + 7);
  const double blot = 0.6 * scuff_noise(u / 0.085, v / 0.040, seed + 8) + 0.4 * scuff_noise(u / 0.030, v / 0.014, seed + 9);
  const double some = scuff_noise(u / 0.24, v / 0.24, seed + 10);
  const double fine = scuff_noise(u / 0.060, v / 0.0034, seed + 11), speck = scuff_noise(u / 0.0090, v / 0.0045, seed + 12);
  const double reach = 0.001 + 0.075 * scuff_ramp(0.52, 0.80, some) * (0.10 + 0.90 * blot) * (0.6 + 0.4 * low);
  const double chip = scuff_ramp(0.42, 0.54, some) *
                      scuff_ramp(1.06, 0.94, e / reach + 0.50 * (tear - 0.5) + 0.60 * (blot - 0.5));
  double h = 0.60 * band + 0.40 * drag + 0.08 * (tear - 0.5) + 0.05 * (fine - 0.5);
  h = h + 0.45 * scuff_ramp(0.590, 0.615, 0.66 * band + 0.34 * drag + 0.10 * (tear - 0.5));
  h = h + (1.10 + 0.10 * drag - h) * chip;
  out[0] = h;
  out[1] = (0.55 * fine + 0.25 * drag + 0.20 * speck - 0.5) * 2;
}

/* the wear of the map's rows y0 .. y1 - 1: high[] its strength before ranking (0: bare .. 65535), gray[] its grain
 * (128: none). scale: meters a sheet texel (the edge distance). The three face directions (side: along the car,
 * by height; top: along the car, by width; ends: across the car, by height) mixed by the normal */
FM4NEWER_API int fm4newer_scuff_wear(const int16_t* map, const uint16_t* dist, const uint8_t* ends, int s, int y0,
                                     int y1, double scale, uint32_t seed, uint16_t* high, uint8_t* gray) {
  int x, y, k;
  if (s <= 0 || y0 < 0 || y1 > s || y0 > y1 || !map || !dist || !ends || !high || !gray) return 1;
  for (y = y0; y < y1; ++y)
    for (x = 0; x < s; ++x) {
      const size_t i = (size_t)y * s + x, o = (size_t)(y - y0) * s + x;
      const int16_t* m = map + 6 * i;
      const int end = ends[i] == 2 || ends[i] == 4;
      double P[3], w[3], sum, h = 0.0, g = 0.0, e, low, r[2];
      if (!m[3] && !m[4] && !m[5]) {
        high[o] = 0;
        gray[o] = 128;
        continue;
      }
      for (k = 0; k < 3; ++k) {
        const double a = m[3 + k] / 32767.0, b = a * a;
        P[k] = m[k] / 4000.0;
        w[k] = b * b;
      }
      w[1] = w[1] * 1.3; /* a hood's or a boot lid's nose still counts as top */
      sum = w[0] + w[1] + w[2];
      e = dist[i] / 3.0 * scale;
      low = scuff_ramp(0.85, 0.30, P[1]); /* the lower body takes more */
      if (end && low < 0.8) low = 0.8;
      for (k = 0; k < 3; ++k) {
        const double q = w[k] / sum;
        if (q < 0.02) continue;
        if (k == 0) scuff_wear(P[2], P[1], e, low, seed + (m[3] < 0 ? 100u : 200u), r);
        if (k == 1 && !end) scuff_wear(P[2], P[0], e, low, seed + 300u, r);
        if (k == 1 && end) scuff_wear(P[0], P[2], e, low, seed + 600u, r);
        if (k == 2) scuff_wear(P[0], P[1], e, low, seed + (m[5] < 0 ? 400u : 500u), r);
        h = h + q * r[0];
        g = g + q * r[1];
      }
      h = py_round(h / 1.6 * 65535.0);
      high[o] = (uint16_t)py_min(65535.0, py_max(1.0, h));
      gray[o] = (uint8_t)py_min(255.0, py_max(0.0, py_round(128.0 + 127.0 * g)));
    }
  return 0;
}

/* how many paint texels of the charts (not of their grown rims) have each strength: count[65536] */
FM4NEWER_API int fm4newer_scuff_count(const uint8_t* paint, const uint8_t* ends, const uint16_t* high, int64_t n,
                                      int64_t* count) {
  int64_t i;
  if (n < 0 || !paint || !ends || !high || !count) return 1;
  memset(count, 0, 65536 * sizeof(int64_t));
  for (i = 0; i < n; ++i)
    if (paint[i] && (ends[i] == 1 || ends[i] == 2)) ++count[high[i]];
  return 0;
}

/* the paint texels: alpha = strength[high], the gray = tone[gray * 256 + alpha], a little warm */
FM4NEWER_API int fm4newer_scuff_texels(const uint8_t* paint, const uint16_t* high, const uint8_t* gray, int64_t n,
                                       const uint8_t* strength, const uint8_t* tone, uint8_t* out) {
  int64_t i;
  if (n < 0 || !paint || !high || !gray || !strength || !tone || !out) return 1;
  for (i = 0; i < n; ++i)
    if (paint[i]) {
      const int a = strength[high[i]], g = tone[gray[i] * 256 + a];
      out[4 * i] = (uint8_t)g;
      out[4 * i + 1] = (uint8_t)(g > 1 ? g - 1 : 0);
      out[4 * i + 2] = (uint8_t)(g > 2 ? g - 2 : 0);
      out[4 * i + 3] = (uint8_t)a;
    }
  return 0;
}

/* Source.ao_maps' opened paint map: each texel the largest of its 3 x 3 neighbors (w x h gray bytes) */
FM4NEWER_API int fm4newer_max3x3(const uint8_t* g, size_t len, int w, int h, uint8_t* out) {
  int x, y;
  if (w <= 0 || h <= 0 || !g || !out || len < (size_t)w * (size_t)h) return 1;
  for (y = 0; y < h; ++y)
    for (x = 0; x < w; ++x) {
      int yy, xx, m = -1;
      for (yy = y - 1 > 0 ? y - 1 : 0; yy < (y + 2 < h ? y + 2 : h); ++yy)
        for (xx = x - 1 > 0 ? x - 1 : 0; xx < (x + 2 < w ? x + 2 : w); ++xx)
          if (g[(size_t)yy * w + xx] > m) m = g[(size_t)yy * w + xx];
      out[(size_t)y * w + x] = (uint8_t)m;
    }
  return 0;
}

/* livery_area_exact's paint triangles: each triangle's livery UVs (uv: 6 doubles, has[t] 0 = no Tri.liv) clamped to the
 * sheet, its g x g blocks marked in area row by block row from its x extent in that row; triangles of area at most
 * point (UV units) left out */
FM4NEWER_API int fm4newer_livery_blocks(const double* uv, const uint8_t* has, int64_t ntri, int g, double point,
                                        uint8_t* area) {
  int64_t t;
  if (g <= 0 || ntri < 0 || !area || (ntri > 0 && (!uv || !has))) return 1;
  for (t = 0; t < ntri; ++t) {
    const double* q = uv + 6 * t;
    double px[3], py[3], y0, y1, fb0, fb1;
    int k, by, b0, b1;
    if (!has[t]) continue;
    if (fabs((q[2] - q[0]) * (q[5] - q[1]) - (q[4] - q[0]) * (q[3] - q[1])) / 2 <= point) continue;
    for (k = 0; k < 3; ++k) {
      px[k] = py_min(1.0, py_max(0.0, q[2 * k])) * g;
      py[k] = py_min(1.0, py_max(0.0, q[2 * k + 1])) * g;
    }
    y0 = py[0], y1 = py[0];
    for (k = 1; k < 3; ++k) {
      if (py[k] < y0) y0 = py[k];
      if (py[k] > y1) y1 = py[k];
    }
    fb0 = py_max(0.0, trunc(y0)), fb1 = py_min(g - 1.0, trunc(y1));
    b0 = (int)fb0, b1 = (int)fb1;
    for (by = b0; by <= b1; ++by) {
      const double lo = py_max(y0, (double)by), hi = py_min(y1, (double)(by + 1));
      double xs[9], mn, mx;
      int n = 0, e, s;
      for (k = 0; k < 3; ++k)
        if (lo <= py[k] && py[k] <= hi) xs[n++] = px[k];
      for (e = 0; e < 3; ++e) {
        const int a = e, b = (e + 1) % 3;
        if (py[a] != py[b])
          for (s = 0; s < 2; ++s) {
            const double yy = s == 0 ? lo : hi;
            const double kk = (yy - py[a]) / (py[b] - py[a]);
            if (0.0 <= kk && kk <= 1.0) xs[n++] = px[a] + kk * (px[b] - px[a]);
          }
      }
      if (n) {
        double fx0, fx1;
        int bx0, bx1, x;
        mn = xs[0], mx = xs[0];
        for (k = 1; k < n; ++k) {
          if (xs[k] < mn) mn = xs[k];
          if (xs[k] > mx) mx = xs[k];
        }
        fx0 = py_max(0.0, trunc(mn)), fx1 = py_min(g - 1.0, trunc(mx));
        if (!isfinite(fx0) || !isfinite(fx1)) return 1;
        bx0 = (int)fx0, bx1 = (int)fx1;
        for (x = bx0; x <= bx1; ++x) area[(size_t)by * g + x] = 1;
      }
    }
  }
  return 0;
}

/* Python's round(x, nd) as the double it returns (s = 10^nd): the bin / s (a correctly rounded quotient: the double
 * nearest bin x 10^-nd, as CPython's decimal round trip gives), -0.0 for a zero bin of a negative x */
static double py_round_nd(double x, double s) {
  const int64_t k = round_bin(x, s);
  if (k == 0) return signbit(x) ? -0.0 : 0.0;
  return (double)k / s;
}

typedef struct {
  double x, z;
  int64_t i;
} RoundedXZ;

/* (x, z) as Python compares tuples of floats (-0.0 equal to 0.0), then the original order */
static int cmp_xz(const void* a, const void* b) {
  const RoundedXZ* p = (const RoundedXZ*)a;
  const RoundedXZ* q = (const RoundedXZ*)b;
  if (p->x < q->x) return -1;
  if (p->x > q->x) return 1;
  if (p->z < q->z) return -1;
  if (p->z > q->z) return 1;
  return p->i < q->i ? -1 : p->i > q->i ? 1 : 0;
}

/* model3car.underside's points: sorted(set((round(x, 4), round(z, 4)) for x, z in pts)) over n (x, z) pairs, into out
 * (2 doubles a point); returns the count (-1 = declined: a value out of round's range here, out of memory).  Equal pairs
 * keep the first one's bits (a set keeps the element first put in: -0.0 against 0.0). */
FM4NEWER_API int64_t fm4newer_round_unique(const double* xz, int64_t n, double* out) {
  RoundedXZ* r;
  int64_t i, k = 0;
  if (n < 0 || (n > 0 && (!xz || !out))) return -1;
  if (n == 0) return 0;
  r = (RoundedXZ*)malloc((size_t)n * sizeof(RoundedXZ));
  if (!r) return -1;
  for (i = 0; i < n; ++i) {
    if (!(fabs(xz[2 * i]) < 1e9) || !(fabs(xz[2 * i + 1]) < 1e9)) {
      free(r);
      return -1;
    }
    r[i].x = py_round_nd(xz[2 * i], 10000.0);
    r[i].z = py_round_nd(xz[2 * i + 1], 10000.0);
    r[i].i = i;
  }
  qsort(r, (size_t)n, sizeof(RoundedXZ), cmp_xz);
  for (i = 0; i < n; ++i) {
    if (k > 0 && out[2 * (k - 1)] == r[i].x && out[2 * (k - 1) + 1] == r[i].z) continue;
    out[2 * k] = r[i].x;
    out[2 * k + 1] = r[i].z;
    ++k;
  }
  free(r);
  return k;
}

/* ------------------------------------------------------------------- add_meshes "grid": a surface's heights */

/* fm23car._surface_heights_py: for each of n (x, z) points, the highest y over the ntri triangles (9 doubles each, the
 * source's corner order) whose (x, z) projection holds it - barycentric s, t from the first corner a, den = v0x v1z -
 * v1x v0z, a face with |den| <= 1e-12 never counts, held where s >= 0, t >= 0 and s + t <= 1, y = a.y + s (b.y - a.y) +
 * t (c.y - a.y), the first face's on a tie - or NaN where none holds it.  s10 > 0: every position is first rounded as Python's round(v, nd)
 * (s10 = 10^nd).  The points are independent: any split of them over calls gives the same values.  1 = declined (a
 * position round can't take, out of memory). */
FM4NEWER_API int fm4newer_surface_heights(const double* tris, int64_t ntri, double s10, const double* xz, int64_t n,
                                          double* out) {
  double* f;
  int64_t i, t;
  if (ntri < 0 || n < 0 || (ntri > 0 && !tris) || (n > 0 && (!xz || !out))) return 1;
  if (n == 0) return 0;
  /* per face: a.x, a.y, a.z, v0x, v0z, v1x, v1z, den, b.y - a.y, c.y - a.y, ok */
  f = (double*)malloc((size_t)(ntri > 0 ? ntri : 1) * 11 * sizeof(double));
  if (!f) return 1;
  for (t = 0; t < ntri; ++t) {
    double p[9], den;
    double* o = f + 11 * t;
    int k;
    for (k = 0; k < 9; ++k) {
      const double v = tris[9 * t + k];
      if (s10 > 0) {
        if (!(fabs(v) < 1e9)) {
          free(f);
          return 1;
        }
        p[k] = py_round_nd(v, s10);
      } else {
        p[k] = v;
      }
    }
    o[0] = p[0], o[1] = p[1], o[2] = p[2];
    o[3] = p[3] - p[0], o[4] = p[5] - p[2], o[5] = p[6] - p[0], o[6] = p[8] - p[2];
    den = o[3] * o[6] - o[5] * o[4];
    o[10] = fabs(den) > 1e-12 ? 1.0 : 0.0;
    o[7] = o[10] != 0.0 ? den : 1.0;
    o[8] = p[4] - p[1], o[9] = p[7] - p[1];
  }
  for (i = 0; i < n; ++i) {
    const double x = xz[2 * i], z = xz[2 * i + 1];
    double best = 0.0;
    int found = 0;
    for (t = 0; t < ntri; ++t) {
      const double* o = f + 11 * t;
      double px, pz, s, u, y;
      if (o[10] == 0.0) continue;
      px = x - o[0], pz = z - o[2];
      s = (px * o[6] - o[5] * pz) / o[7];
      u = (o[3] * pz - px * o[4]) / o[7];
      if (!(s >= 0 && u >= 0 && s + u <= 1)) continue;
      y = o[1] + s * o[8] + u * o[9];
      if (!found || y > best) best = y, found = 1;
    }
    out[i] = found ? best : NAN;
  }
  free(f);
  return 0;
}

/* ------------------------------------------------------------------------------------- backfire point records */

static void put_be32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

static void put_bef(uint8_t* p, double v) {
  const float f = (float)v; /* struct.pack(">f"): the double rounded to nearest */
  uint32_t u;
  memcpy(&u, &f, 4);
  put_be32(p, u);
}

/* _backfire_records_py(points): n records of 0x8C bytes into out (n * 0x8C), big-endian: u32 0, i32 -1, a 4 x 4 matrix
 * (identity axes, the point as its translation row, 1), a 4 x 4 identity, u32 id (3 for a lone point; else 2 and the
 * last 3). xyz: n x 3 doubles. */
FM4NEWER_API int fm4newer_backfire_records(const double* xyz, int n, uint8_t* out) {
  int k, j;
  if (n < 1 || n > 1000) return -1;
  for (k = 0; k < n; ++k) {
    uint8_t* r = out + (size_t)k * 0x8C;
    put_be32(r, 0);
    put_be32(r + 4, 0xFFFFFFFFu);
    for (j = 0; j < 16; ++j) put_bef(r + 8 + 4 * j, j < 12 ? (j % 5 == 0 ? 1.0 : 0.0) : j == 15 ? 1.0 : xyz[3 * k + j - 12]);
    for (j = 0; j < 16; ++j) put_bef(r + 72 + 4 * j, j % 5 == 0 ? 1.0 : 0.0);
    put_be32(r + 136, k == n - 1 ? 3u : 2u);
  }
  return 0;
}
