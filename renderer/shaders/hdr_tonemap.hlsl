// HDR output (Executor::RecordHdrToneMap): FM4's final composite -
// its tone mapping - done again beside the game's own draw, for each pixel of that draw's part of
// the screen, right after it. Two results:
// - `reference`: the game's composite itself, read from its render target (`composite`) before
//   anything else is drawn there: where the frontbuffer still holds exactly this at the swap,
//   nothing was drawn over the scene (Executor::ComposeHdr; the HUD, menus and fades come after
//   this draw, in the same render target).
// - `hdr`: that pixel as the display shows it (its gamma ramp, then the 2.2 power of an SDR
//   display; display-linear BT.709, 1 = SDR white = the paper white), with the highlights the SDR
//   curve compresses and clips going on up to the display's peak. Alpha 1 where this pass's own
//   SDR result matches the composite (within a 10-bit step: the scene the expansion was computed
//   from is the one shown there), 0 where not - the depth-of-field variants' blurred parts, which
//   this pass does not blur.
//
// The game's shaders (default.xex 0.0.4.8; the tone-map draws: vertex shader 50FDB5D3AB1CC2D8,
// pixel shader variants in exec\hdr.h), read from their microcode (fpk translate, FPK_DISASM):
// vertex: L = the exposure texture (t17, 32x32 R32F, the GPU's luminance measurement) at
//   (c255.y, c255.y); the exposure in stops is piecewise linear in L over the segments
//   c2.x-c2.y-c2.z-c2.w with values c3.x-c3.w, plus c5.w; the white's tone-mapped value f(W), W =
//   c4.x, with the curve's constants c4 (A in .y, B in .z) and c6 (C*B, D*F, D*E, E/F). The
//   scene's texture coordinate uv0 = c255.x (1) - the quad's coordinate (its vertices' second
//   attribute); the bloom's uv0 * c1.x + c1.yz; the vignette's position uv0 * c1.x + c255.z +
//   c1.yz.
// pixel: x = scene(t0)^2 + bloom(t2)^2 (both stored as square roots, read with exp_adjust 1 and
//   2); Hable's filmic curve per channel, f(e x) = (ex (A ex + CB) + DE) / (ex (A ex + B) + DF) -
//   E/F with e = 2^stops; f / f(W) * scale + offset are the coordinates into a 16^3 grading LUT
//   (t7); [a vignette: the LUT's colour towards a colour by sat(|q.q + c255.y|^p) * strength, q the
//   position through a 2x2 transform]; a saturation matrix (rows R, G, B, dot with (rgb, 1),
//   saturated); out = sqrt. W = 1: the curve is cut at e x = 1 (the LUT's last texel), so
//   everything brighter is SDR white.

struct ToneMapConstants {
  float4 vs_c1, vs_c2, vs_c3, vs_c4, vs_c5, vs_c6, vs_c255;
  float4 hable_ab;       // the pixel shader's: A in .y, B in .z
  float4 hable_c;        // C*B, D*F, D*E, E/F
  float4 lut;            // x scale, y offset
  float4 saturation[3];  // rows R, G, B
  float4 vignette[3];    // transform; .w power; colour, .w strength
  float4 ps_c255;
  // The highlights' curve (Executor::RecordHdrToneMap): x = e x at the knee, y = the display value
  // there, z = the SDR curve's slope there, w = the peak (paper white = 1).
  float4 curve;
  // x, y: 2^exp_adjust of the scene's and the bloom's fetch; z: 1 = the vignette is drawn; w: 1 =
  // `flare` holds this frame's sun flare.
  float4 adjust;
  int4 rect;     // host pixels written: x0, y0, x1, y1 (end exclusive)
  float4 screen;  // the screen in host pixels: width, height, 1 / width, 1 / height
  // The translator's rounding offset (1.5 / 1024 texel, dxbc_translator_fetch.cpp) added to each
  // fetch's normalized coordinates: the scene's (xy) and the bloom's (zw); the LUT's (xyz).
  float4 offsets;
  float4 lut_offset;
  // The render target's pixel of a screen pixel: + xy (predicated tiling moves the bands).
  int4 target_offset;
  // The quad's scene coordinate uv0 at a host pixel's centre: (p + 0.5) * xy + zw (from its
  // vertices, Executor::RecordHdrToneMap: the races' quad turns the scene by 180 degrees, the
  // menus' not).
  float4 uv_map;
};
ConstantBuffer<ToneMapConstants> c : register(b0);
Texture2D<float4> scene : register(t0);
Texture2D<float4> bloom : register(t1);
Texture3D<float4> grading : register(t2);
Texture2D<float4> exposure : register(t3);
// Per 10-bit code: display-linear R, G, B - the presenter's gamma ramp, then the 2.2 power.
Buffer<float4> linear_table : register(t4);
// The game's render target as its tone-map draw left it (4x MSAA in the menus: every sample of a
// pixel holds the same full-screen value).
#if COMPOSITE_MSAA
Texture2DMS<float4> composite : register(t5);
#else
Texture2D<float4> composite : register(t5);
#endif
// The sun flare's own light at the scene texture's place, in the scene's units (Executor::
// RecordSunFlare, hdr_flare.hlsl): its centre would come out far above the paper white
// as a hard disc, where the Xbox 360's SDR shows a diffuse glow (everything above white clipped).
Texture2D<float4> flare : register(t6);
SamplerState linear_clamp : register(s0);
SamplerState point_clamp : register(s1);
// R16G16B16A16_FLOAT and R10G10B10A2_UNORM (exec\hdr_passes.cpp); SPIR-V says so (else Rgba32f,
// undefined on these views by Vulkan's rules - the validation run). DXIL ignores it.
[[vk::image_format("rgba16f")]] RWTexture2D<float4> hdr : register(u0);
[[vk::image_format("rgb10a2")]] RWTexture2D<unorm float4> reference : register(u1);

float LinearOf(float v, uint channel) {
  const float p = saturate(v) * 1023.0;
  const uint i = min(uint(p), 1022u);
  return lerp(linear_table[i][channel], linear_table[i + 1][channel], p - float(i));
}

// The game's curve for e x (before the division by f(W)), as its pixel shader computes it.
float3 Hable(float3 x, float e) {
  const float Ae = c.hable_ab.y * e;
  const float3 t1 = Ae * x + c.hable_ab.z;
  const float3 ex = x * e;
  float3 n = Ae * x + c.hable_c.x;
  n = ex * n + c.hable_c.z;
  const float3 d = ex * t1 + c.hable_c.y;
  return n * rcp(d) - c.hable_c.w;
}

// How much brighter than the SDR picture the HDR one is at e x (one channel): 1 up to the knee,
// then the ratio of the highlights' curve to the SDR curve as the display shows it (the SDR curve
// stops at SDR white; the highlights' one goes on with the SDR curve's slope at the knee and
// eases into the peak: k + (P - k) u / sqrt(1 + u^2)).
float Expansion(float ex, float y, uint channel) {
  if (ex <= c.curve.x || c.curve.w <= c.curve.y) return 1.0;
  const float room = c.curve.w - c.curve.y;
  const float u = c.curve.z * (ex - c.curve.x) / room;
  const float wanted = c.curve.y + room * u * rsqrt(1.0 + u * u);
  const float sdr = LinearOf(sqrt(saturate(y)), channel);
  return max(wanted / max(sdr, 1.0e-4), 1.0);
}

// The game's pixel shader from its scene value x (s^2 + bloom^2) on: the SDR result (its render
// target's value, square-rooted) and `y`, the curve's value with SDR white = 1.
float3 Sdr(float3 x, float e, float fw, float2 uv0, out float3 y) {
  const float3 h = Hable(x, e);
  float3 g = grading.SampleLevel(linear_clamp,
                                 (rcp(fw) * c.lut.x) * h + c.lut.y + c.lut_offset.xyz, 0.0).rgb;
  y = h * rcp(fw);
  if (c.adjust.z != 0.0) {
    const float2 pos = uv0 * c.vs_c1.x + c.vs_c255.z + c.vs_c1.yz;
    const float2 q = pos.xx * c.vignette[0].xz + pos.yy * c.vignette[0].yw;
    float v = saturate(exp2(c.vignette[1].w * log2(abs(dot(q, q) + c.ps_c255.y))));
    v *= c.vignette[2].w;
    g = v * (c.vignette[2].rgb - g) + g;
  }
  const float4 g1 = float4(g, 1.0);
  const float3 z = saturate(float3(dot(c.saturation[0], g1), dot(c.saturation[1], g1),
                                   dot(c.saturation[2], g1)));
  return sqrt(z);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const int2 p = c.rect.xy + int2(id.xy);
  if (any(p >= c.rect.zw)) return;
  // The exposure (the game's vertex shader).
  const float L = exposure.SampleLevel(point_clamp, c.vs_c255.yy, 0.0).x;
  float lo, hi, ev_lo, ev_hi;
  if (c.vs_c2.y > L) {
    lo = c.vs_c2.x; hi = c.vs_c2.y; ev_lo = c.vs_c3.x; ev_hi = c.vs_c3.y;
  } else if (L >= c.vs_c2.z) {
    lo = c.vs_c2.z; hi = c.vs_c2.w; ev_lo = c.vs_c3.z; ev_hi = c.vs_c3.w;
  } else {
    lo = c.vs_c2.y; hi = c.vs_c2.z; ev_lo = c.vs_c3.y; ev_hi = c.vs_c3.z;
  }
  const float t = saturate((L - lo) * rcp(hi - lo));
  const float e = exp2(t * (ev_hi - ev_lo) + (ev_lo + c.vs_c5.w));
  const float aw = c.vs_c4.y * c.vs_c4.x;
  const float fw = ((aw + c.vs_c6.x) * c.vs_c4.x + c.vs_c6.z) *
                       rcp((c.vs_c4.z + aw) * c.vs_c4.x + c.vs_c6.y) - c.vs_c6.w;
  // The pixel shader, at the scene coordinate the vertex shader gives this pixel.
  const float2 uv0 = (float2(p) + 0.5) * c.uv_map.xy + c.uv_map.zw;
  const float3 s = scene.SampleLevel(point_clamp, uv0 + c.offsets.xy, 0.0).rgb * c.adjust.x;
  const float3 b = bloom.SampleLevel(linear_clamp, uv0 * c.vs_c1.x + c.vs_c1.yz + c.offsets.zw,
                                     0.0).rgb * c.adjust.y;
  const float3 x = s * s + b * b;
  float3 y;  // SDR white = 1
  const float3 sdr = Sdr(x, e, fw, uv0, y);
  // The game's own pixel (its render target), and whether this pass made the same.
  const int2 at = p + c.target_offset.xy;
#if COMPOSITE_MSAA
  const float3 game = composite.Load(at, 0).rgb;
#else
  const float3 game = composite.Load(int3(at, 0)).rgb;
#endif
  const uint3 code = uint3(saturate(game) * 1023.0 + 0.5);
  const int3 off = int3(uint3(sdr * 1023.0 + 0.5)) - int3(code);
  const bool same = all(abs(off) <= 1);
  reference[p] = float4(float3(code) / 1023.0, 1.0);
  // The game's pixel as the display shows it (its 10-bit code through the gamma ramp), and the HDR
  // one: brighter by the highlights' expansion of each channel.
  const float3 shown = float3(linear_table[code.r].r, linear_table[code.g].g,
                              linear_table[code.b].b);
  const float3 ex = x * e;
  float3 out_hdr = shown * float3(Expansion(ex.r, y.r, 0), Expansion(ex.g, y.g, 1),
                                  Expansion(ex.b, y.b, 2));
  // The sun flare: the scene without its light gets the highlights' expansion, and the
  // light goes back on as the SDR picture shows it - no brighter than what SDR adds, so never above
  // the paper white's worth - so the sun stays the Xbox 360's diffuse glow while other highlights
  // keep their range.
  if (c.adjust.w != 0.0) {
    const float3 f = flare.SampleLevel(point_clamp, uv0 + c.offsets.xy, 0.0).rgb;
    if (any(f > 0.0)) {
      // The scene without the flare's light; the bloom without its glow, taken as the flare's share
      // of the scene here (the bloom is the scene blurred: near the flare's centre mostly its own).
      const float3 s2 = max(s - f, 0.0);
      const float3 b2 = b * saturate(s2 / max(s, 1.0e-4));
      const float3 x2 = s2 * s2 + b2 * b2;
      float3 y2;
      const float3 sdr2 = Sdr(x2, e, fw, uv0, y2);
      const float3 shown2 = float3(LinearOf(sdr2.r, 0), LinearOf(sdr2.g, 1), LinearOf(sdr2.b, 2));
      const float3 ex2 = x2 * e;
      out_hdr = shown2 * float3(Expansion(ex2.r, y2.r, 0), Expansion(ex2.g, y2.g, 1),
                                Expansion(ex2.b, y2.b, 2)) +
                max(shown - shown2, 0.0);
    }
  }
  hdr[p] = float4(out_hdr, same ? 1.0 : 0.0);
}
