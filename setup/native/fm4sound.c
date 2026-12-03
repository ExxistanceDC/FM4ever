/* fm4sound: Forza Motorsport (2023)'s engine sounds for FM4 (scripts\data\fm23sound.py), as C for the
 * dev build and FM4ever Setup alike. scripts\data\sound_native.py binds it through ctypes (the fm4native library).
 *   - fm4sound_vorbis_decode: one FSB5 sample of FMOD's Vorbis to 16-bit PCM, with libvorbis 1.3.7 / libogg 1.3.5
 *     (setup/thirdparty, BSD): the only decoder the sounds are made with. FMOD keeps two of Vorbis's three headers
 *     out of the file; the identification header is made here, the comment header is empty, and the setup header
 *     comes from the caller (fm23sound.py finds it in the player's own FM2023 install). Floats to 16 bits as
 *     (int)(x * 32767.0f), clamped; exactly the FSB5's sample count.
 *   - fm4sound_selftest: the only C library maths in the decoding is the MDCT's cos / sin tables (mdct_init, float
 *     values of double cos / sin). Every one of them is at least 67,000 double ulps from a float rounding midpoint
 *     (computed exactly), so any C library's cos / sin gives the same tables; their bits are still
 *     hashed against the dev build's before decoding, and a build that differs refuses (the car then keeps its
 *     sound donor's sound) instead of making different bytes.
 *   - the generator's inner loops (fm23sound.py Build.pcm / ms, render_voice, _filter, premix's sum, seamless, _rms,
 *     limit_loop, the 16-bit conversions): each does exactly what its Python does, in the same order of floating-
 *     point operations, so both give the same bytes (the Python stays the reference, FM4_SOUND_PURE=1 runs it).
 *     The sums of squares are CPython's sum() of floats (3.12 and later: Neumaier's compensated sum).
 *   - fm4sound_fadpcm_decode: FMOD's FADPCM (FSB5 codec 16, an FM7 `media` folder's car banks) to 16-bit PCM, integer
 *     arithmetic only; fm23sound.py's _py_fadpcm is its Python twin (the same bytes; the format is described there).
 *     Libraries built before it lack the symbol: sound_native.py then runs the Python.
 *
 * Plain portable C99. FP_CONTRACT is off here and in the build (-ffp-contract=off): no fused multiply-adds, so every
 * expression rounds as the Python one does; libvorbis is built the same way (no -ffast-math). */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "vorbis/codec.h"
#include "codec_internal.h"
#include "mdct.h"

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4SOUND_API __declspec(dllexport)
#else
#define FM4SOUND_API __attribute__((visibility("default")))
#endif

/* The interface version: sound_native.py checks it before use. */
#define FM4SOUND_VERSION 1

/* FNV-1a 64 of the MDCT tables (n = 256 and 2048: trig, bitrev, scale) as the Windows build makes them. */
#define FM4SOUND_TABLE_HASH 0x677bff156b788bdeull

FM4SOUND_API int fm4sound_version(void) { return FM4SOUND_VERSION; }

static uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const uint8_t* b = (const uint8_t*)p;
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001b3ull;
  return h;
}

static uint64_t fnv32(uint64_t h, uint32_t v) {
  const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  return fnv(h, b, 4);
}

static uint64_t table_hash(void) {
  uint64_t h = 0xcbf29ce484222325ull;
  const int sizes[2] = {256, 2048};
  for (int k = 0; k < 2; ++k) {
    mdct_lookup m;
    memset(&m, 0, sizeof m);
    mdct_init(&m, sizes[k]);
    const int n = sizes[k];
    for (int i = 0; i < n + n / 4; ++i) {
      uint32_t u;
      memcpy(&u, &m.trig[i], 4);
      h = fnv32(h, u);
    }
    for (int i = 0; i < n / 4; ++i) h = fnv32(h, (uint32_t)m.bitrev[i]);
    uint32_t s;
    memcpy(&s, &m.scale, 4);
    h = fnv32(h, s);
    mdct_clear(&m);
  }
  return h;
}

static int tables_ok = -1;

/* 0 when the tables match, 1 when they don't; *hash: this build's hash. */
FM4SOUND_API int fm4sound_selftest(uint64_t* hash) {
  const uint64_t h = table_hash();
  if (hash) *hash = h;
  tables_ok = h == FM4SOUND_TABLE_HASH;
  return tables_ok ? 0 : 1;
}

/* One FSB5 sample (its data: packets, each a u16 size and the packet) to `frames` frames of interleaved int16.
 * Returns the frames decoded (any short of `frames` left 0), or < 0: -1 bad arguments, -2 a header refused, -3 the
 * tables' self-test failed, -4 out of memory, -5 a floor type other than 1 (not covered by the self-test). */
FM4SOUND_API int64_t fm4sound_vorbis_decode(const uint8_t* data, size_t n, const uint8_t* setup, size_t setup_n,
                                            int channels, int rate, int64_t frames, int16_t* out) {
  if (!data || !setup || !out || channels < 1 || channels > 2 || rate <= 0 || frames < 0) return -1;
  if (tables_ok < 0) fm4sound_selftest(NULL);
  if (!tables_ok) return -3;
  memset(out, 0, (size_t)frames * (size_t)channels * sizeof(int16_t));
  unsigned char id[30] = {1, 'v', 'o', 'r', 'b', 'i', 's'};
  id[11] = (unsigned char)channels;
  id[12] = (unsigned char)(rate & 255);
  id[13] = (unsigned char)((rate >> 8) & 255);
  id[14] = (unsigned char)((rate >> 16) & 255);
  id[15] = (unsigned char)((rate >> 24) & 255);
  id[28] = (11 << 4) | 8; /* block sizes 256 / 2048 */
  id[29] = 1;
  unsigned char comment[16] = {3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0, 1};
  vorbis_info vi;
  vorbis_comment vc;
  vorbis_info_init(&vi);
  vorbis_comment_init(&vc);
  ogg_packet op;
  memset(&op, 0, sizeof op);
  int64_t got = -2;
  op.packet = id;
  op.bytes = 30;
  op.b_o_s = 1;
  op.packetno = 0;
  if (vorbis_synthesis_headerin(&vi, &vc, &op)) goto done_info;
  op.packet = comment;
  op.bytes = sizeof comment;
  op.b_o_s = 0;
  op.packetno = 1;
  if (vorbis_synthesis_headerin(&vi, &vc, &op)) goto done_info;
  op.packet = (unsigned char*)setup;
  op.bytes = (long)setup_n;
  op.packetno = 2;
  if (vorbis_synthesis_headerin(&vi, &vc, &op)) goto done_info;
  {
    const codec_setup_info* ci = (const codec_setup_info*)vi.codec_setup;
    for (int i = 0; i < ci->floors; ++i) {
      if (ci->floor_type[i] != 1) {
        got = -5;
        goto done_info;
      }
    }
  }
  {
    vorbis_dsp_state vd;
    vorbis_block vb;
    if (vorbis_synthesis_init(&vd, &vi)) goto done_info;
    if (vorbis_block_init(&vd, &vb)) {
      vorbis_dsp_clear(&vd);
      goto done_info;
    }
    got = 0;
    size_t pos = 0;
    ogg_int64_t pk = 3;
    while (pos + 2 <= n && got < frames) {
      const size_t sz = (size_t)data[pos] | (size_t)data[pos + 1] << 8;
      pos += 2;
      if (sz == 0 || pos + sz > n) break;
      op.packet = (unsigned char*)data + pos;
      op.bytes = (long)sz;
      op.packetno = pk++;
      pos += sz;
      if (vorbis_synthesis(&vb, &op) == 0) vorbis_synthesis_blockin(&vd, &vb);
      float** pcm;
      int k;
      while ((k = vorbis_synthesis_pcmout(&vd, &pcm)) > 0) {
        int take = k;
        if ((int64_t)take > frames - got) take = (int)(frames - got);
        for (int i = 0; i < take; ++i) {
          for (int c = 0; c < channels; ++c) {
            const float v = pcm[c][i] * 32767.0f;
            int s;
            if (v != v) s = 0;
            else if (v >= 32767.0f) s = 32767;
            else if (v <= -32768.0f) s = -32768;
            else s = (int)v;
            out[(got + i) * channels + c] = (int16_t)s;
          }
        }
        got += take;
        vorbis_synthesis_read(&vd, k);
        if (got >= frames) break;
      }
    }
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
  }
done_info:
  vorbis_comment_clear(&vc);
  vorbis_info_clear(&vi);
  return got;
}

/* --------------------------------------------------------------------------------------------------- FADPCM */

/* Per channel, frames of 0x8C bytes for 256 samples (a stereo sample's frames interleaved: left, right): u32 LE
 * coefficient indices and u32 LE shifts (a nibble per 32-sample group, the first group in the low nibble), i16 LE
 * hist1 (the sample before the frame) and hist2, then 0x80 data bytes, 4 u32 LE words per group, the first sample
 * in each word's low nibble. Per nibble n: s = signed(n) << (shift + 6) (exactly sign_extend(n << 28) >> (22 - shift)),
 * s = floor((s + hist1 * c1 - hist2 * c2) / 64), clamped to 16 bits. Coefficients (c1, c2) by index: (0, 0),
 * (60, 0), (122, 60), (115, 52), (98, 55), every other index (0, 0) (348 FM7 car banks use indices 0-4 only). */
static const int fadpcm_coefs[16][2] = {{0, 0}, {60, 0}, {122, 60}, {115, 52}, {98, 55}};

static int64_t floor_div64(int64_t v) { return v >= 0 ? v / 64 : -((-v + 63) / 64); }

/* `frames` frames of interleaved int16 from FADPCM data[n] of `channels` channels. Returns the frames decoded, or
 * -1 bad arguments, -6 the data is shorter than the frames need. */
FM4SOUND_API int64_t fm4sound_fadpcm_decode(const uint8_t* data, size_t n, int channels, int64_t frames, int16_t* out) {
  if (!data || !out || channels < 1 || channels > 2 || frames < 0) return -1;
  const int64_t blocks = (frames + 255) / 256;
  if ((uint64_t)blocks * (uint64_t)channels * 0x8Cu > (uint64_t)n) return -6;
  for (int c = 0; c < channels; ++c) {
    for (int64_t fi = 0; fi < blocks; ++fi) {
      const uint8_t* p = data + ((size_t)fi * (size_t)channels + (size_t)c) * 0x8Cu;
      const uint32_t ci = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
      const uint32_t sh = (uint32_t)p[4] | (uint32_t)p[5] << 8 | (uint32_t)p[6] << 16 | (uint32_t)p[7] << 24;
      int64_t hist1 = (int16_t)(uint16_t)((uint16_t)p[8] | (uint16_t)p[9] << 8);
      int64_t hist2 = (int16_t)(uint16_t)((uint16_t)p[10] | (uint16_t)p[11] << 8);
      const uint8_t* q = p + 12;
      int64_t at = fi * 256;
      for (int g = 0; g < 8; ++g) {
        const int c1 = fadpcm_coefs[(ci >> (4 * g)) & 15][0], c2 = fadpcm_coefs[(ci >> (4 * g)) & 15][1];
        const int shift = (int)((sh >> (4 * g)) & 15) + 6;
        for (int w = 0; w < 4; ++w, q += 4) {
          const uint32_t word = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
          for (int k = 0; k < 8; ++k, ++at) {
            const int nib = (int)((word >> (4 * k)) & 15);
            const int64_t sn = (int64_t)((nib ^ 8) - 8);
            int64_t s = floor_div64(sn * ((int64_t)1 << shift) + hist1 * c1 - hist2 * c2);
            if (s > 32767) s = 32767;
            else if (s < -32768) s = -32768;
            hist2 = hist1;
            hist1 = s;
            if (at < frames) out[at * channels + c] = (int16_t)s;
          }
        }
      }
    }
  }
  return frames;
}

/* ------------------------------------------------------------------------------------------- the generator */

/* Build.pcm: the first channel of `frames` interleaved frames, less its mean (Python: an exact integer sum, then
 * int / int, correctly rounded as this double division is), / 32768. */
FM4SOUND_API int fm4sound_pcm(const int16_t* a, int64_t frames, int channels, double* out) {
  if (!a || !out || channels < 1 || frames < 0) return -1;
  int64_t sum = 0;
  for (int64_t i = 0; i < frames; ++i) sum += a[i * channels];
  const double dc = (double)sum / (double)(frames > 1 ? frames : 1);
  for (int64_t i = 0; i < frames; ++i) out[i] = ((double)a[i * channels] - dc) / 32768.0;
  return 0;
}

/* CPython's sum() of floats (3.12+): Neumaier's compensated sum, the compensation added at the end when non-zero
 * and finite. Here of x[0], x[step], ... squared; returns the sum. */
FM4SOUND_API double fm4sound_sumsq(const double* x, int64_t n, int64_t step) {
  double f = 0.0, c = 0.0;
  if (step < 1) step = 1;
  for (int64_t i = 0; i < n; i += step) {
    const double v = x[i] * x[i];
    const double t = f + v;
    if (fabs(f) >= fabs(v)) c += (f - t) + v;
    else c += (v - t) + f;
    f = t;
  }
  if (c != 0.0 && isfinite(c)) f += c;
  return f;
}

/* render_voice: n samples of the looping pcm[L] at `ratio` from `start` (a whole number: Python's start % L, as
 * integers; others are declined), 4-point Hermite. A ratio that isn't finite, is negative or is a whole loop or
 * more (from a bank's pitch values) is declined too: one subtraction keeps pos inside the sample only below L. */
FM4SOUND_API int fm4sound_render(const double* pcm, int64_t L, double ratio, int64_t n, double start, double* out) {
  if (!pcm || !out || L < 1 || n < 0) return -1;
  if (!(ratio >= 0.0 && ratio < (double)L)) return -1;
  if (!(start > -9.0e15 && start < 9.0e15) || start != (double)(int64_t)start) return -1;
  int64_t s0 = (int64_t)start % L;
  if (s0 < 0) s0 += L;
  double pos = (double)s0;
  for (int64_t i = 0; i < n; ++i) {
    const int64_t k = (int64_t)pos;
    const double f = pos - (double)k;
    const double xm1 = pcm[k == 0 ? L - 1 : k - 1], x0 = pcm[k], x1 = pcm[(k + 1) % L], x2 = pcm[(k + 2) % L];
    const double c1 = 0.5 * (x1 - xm1);
    const double c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
    const double c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
    out[i] = ((c3 * f + c2) * f + c1) * f + x0;
    pos += ratio;
    if (pos >= (double)L) pos -= (double)L;
  }
  return 0;
}

/* _filter: the biquad c = (b0, b1, b2, a1, a2) over x (out may be x). */
FM4SOUND_API int fm4sound_biquad(const double* x, int64_t n, const double* c, double* out) {
  if (!x || !c || !out || n < 0) return -1;
  const double b0 = c[0], b1 = c[1], b2 = c[2], a1 = c[3], a2 = c[4];
  double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
  for (int64_t i = 0; i < n; ++i) {
    const double xi = x[i];
    const double yi = b0 * xi + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1;
    x1 = xi;
    y2 = y1;
    y1 = yi;
    out[i] = yi;
  }
  return 0;
}

/* premix: acc[i] += g * x[i]. */
FM4SOUND_API int fm4sound_add_scaled(double* acc, const double* x, int64_t n, double g) {
  if (!acc || !x || n < 0) return -1;
  for (int64_t i = 0; i < n; ++i) acc[i] += g * x[i];
  return 0;
}

/* seamless: out = x[:length] with its first xf samples x[i] * sinw[i] + x[length + i] * cosw[i] (the weights from
 * the caller: Python's math.sin / cos, so both sides use the same values). */
FM4SOUND_API int fm4sound_seamless(const double* x, int64_t length, int64_t xf, const double* sinw, const double* cosw,
                                   double* out) {
  if (!x || !out || length < xf || xf < 0) return -1;
  memmove(out, x, (size_t)length * sizeof(double));
  for (int64_t i = 0; i < xf; ++i) out[i] = x[i] * sinw[i] + x[length + i] * cosw[i];
  return 0;
}

/* limit_loop over x[i] * scale (scale 1: x itself): y the limited loop; stats[0] the smallest gain, stats[1] the
 * number of gains under 0.944, stats[2] 1 when any sample needed a gain under 1 (else y is the scaled loop and the
 * Python returns 0, 0). Python's min(a, b) keeps a unless b < a. */
FM4SOUND_API int fm4sound_limit(const double* x, int64_t n, double scale, double ceiling, int lookahead, int release,
                                double* y, double* stats) {
  if (!x || !y || !stats || n < 1 || lookahead < 0 || release < 1) return -1;
  const int64_t ne = 2 * n + (n < lookahead ? n : lookahead); /* raw + raw + raw[:lookahead] */
  double* raw = (double*)malloc((size_t)n * sizeof(double));
  double* ext = (double*)malloc((size_t)ne * sizeof(double));
  int64_t* q = (int64_t*)malloc((size_t)ne * sizeof(int64_t));
  if (!raw || !ext || !q) {
    free(raw);
    free(ext);
    free(q);
    return -4;
  }
  int any = 0;
  for (int64_t i = 0; i < n; ++i) {
    const double s = x[i] * scale;
    y[i] = s;
    if (s != 0.0) {
      const double v = ceiling / fabs(s);
      raw[i] = v < 1.0 ? v : 1.0;
    } else {
      raw[i] = 1.0;
    }
    if (raw[i] < 1.0) any = 1;
  }
  stats[0] = 1.0;
  stats[1] = 0.0;
  stats[2] = any;
  if (!any) {
    free(raw);
    free(ext);
    free(q);
    return 0;
  }
  for (int64_t i = 0; i < ne; ++i) ext[i] = raw[i < n ? i : (i < 2 * n ? i - n : i - 2 * n)];
  /* lk[i] = the minimum of ext[i .. i + lookahead] (a monotonic queue from the end), then the gain's recovery; the
   * second pass (i >= n) is the circular steady state */
  double* lk = (double*)malloc((size_t)(2 * n) * sizeof(double));
  if (!lk) {
    free(raw);
    free(ext);
    free(q);
    return -4;
  }
  int64_t head = 0, tail = 0; /* q[head .. tail): indices, decreasing from head to tail */
  for (int64_t i = ne - 1; i >= 0; --i) {
    while (tail > head && ext[q[tail - 1]] >= ext[i]) --tail;
    q[tail++] = i;
    while (q[head] > i + lookahead) ++head;
    if (i < 2 * n) lk[i] = ext[q[head]];
  }
  const double a = 1.0 / (double)release;
  double g = 1.0, worst = 0.0;
  int64_t under = 0;
  for (int64_t i = 0; i < 2 * n; ++i) {
    const double r = g + (1.0 - g) * a;
    g = r < lk[i] ? r : lk[i];
    if (i >= n) {
      const int64_t j = i - n;
      y[j] = y[j] * g;
      if (j == 0 || g < worst) worst = g;
      if (g < 0.944) ++under;
    }
  }
  stats[0] = worst;
  stats[1] = (double)under;
  free(lk);
  free(raw);
  free(ext);
  free(q);
  return 0;
}

/* to16: mode 0 int(round(x * scale * 32767)) (round half to even), mode 1 int(x * 32767) (truncated); both clamped
 * to -32767 .. 32767. */
FM4SOUND_API int fm4sound_to16(const double* x, int64_t n, double scale, int mode, int16_t* out) {
  if (!x || !out || n < 0) return -1;
  for (int64_t i = 0; i < n; ++i) {
    const double v = mode == 0 ? (x[i] * scale) * 32767.0 : x[i] * 32767.0;
    const double r = mode == 0 ? nearbyint(v) : trunc(v);
    out[i] = (int16_t)(r >= 32767.0 ? 32767 : (r <= -32767.0 ? -32767 : (int)r));
  }
  return 0;
}
